#pragma once

#include <Acheron/Content/ImpostorAsset.h>
#include <Acheron/Content/Phase3Assets.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/Content/TextureStreamer.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/TlsfAllocator.h>
#include <functional>
#include <Acheron/Math/Math.h>
#include <Acheron/Reflect/Reflect.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::content
{
    using reflect::AssetKind;
    using reflect::AssetRef;

    // GPU vertex layout (48 bytes) — matches Shaders/World/WorldShared.hlsli
    struct Vertex
    {
        Vec3 position;
        Vec3 normal;
        Vec4 tangent{ 1.0f, 0.0f, 0.0f, 1.0f };  // xyz tangent, w = bitangent sign
        Vec2 uv;
    };
    static_assert(sizeof(Vertex) == 48);

    struct MeshData
    {
        std::vector<Vertex> vertices;
        std::vector<u32> indices;
        std::vector<SkinWeight> skinWeights;  // optional; matches vertices.size() for skeletal meshes
        std::vector<MorphTarget> morphs;      // T13.6: optional
        bool rayOnly{ false };                // T11.1: only ever a BLAS: no meshlets, no CPU copy
        // T11.5: levels of detail that were made with the mesh (leaves cannot be simplified), over the same vertices.
        struct Lod { std::vector<u32> indices; f32 error; };
        std::vector<Lod> lods;
        bool windHierarchy{ false };          // T11.5: tangent.w carries packTreeWind()
    };

    // T13.6: normals of the morphed shapes from their triangles, for targets that come without. Vertices at one place count as one.
    void computeMorphNormals(MeshData& data);
    // T13.7: levels of detail for a skinned mesh, and its vertices in the order of the coarsest level that uses them: a level then
    // needs the first MeshLod::vertexCount of them, so a character far away skins only those. Everything by vertex moves along.
    void makeSkinnedLods(MeshData& data);
    [[nodiscard]] std::string checkSkinnedLods();  // self-test, with the growing vertex pool; empty = fine

    // GPU meshlet: <= 64 vertices / <= 124 triangles with bounds for GPU culling.
    struct Meshlet
    {
        u32 vertexOffset{ 0 };    // into the meshlet vertex list (global vertex indices)
        u32 triangleOffset{ 0 };  // into the packed triangle list (3 x u8 per u32)
        u32 vertexCount{ 0 };
        u32 triangleCount{ 0 };
        Vec4 sphere{};            // mesh-space bounding sphere
        Vec4 cone{};              // normal cone axis + sin(spread) cutoff (> 1 = never cull)
    };
    static_assert(sizeof(Meshlet) == 48);

    // T10.3: GPU records of the cluster hierarchies (Shaders/World/ClusterLod.hlsl). A cluster of a
    // hierarchy is also a Meshlet (MeshAsset::dagMeshletOffset + its index), so every meshlet path draws it.
    struct DagGroupGpu
    {
        Vec4 lodSphere{};      // mesh space; encloses the member clusters' lodSpheres
        f32 error{ 0 };        // error of the clusters made from this group (3e38: the roots' pseudo-group)
        u32 firstMember{ 0 };  // into the member list (cluster index within the mesh)
        u32 memberCount{ 0 };
        u32 page{ 0xFFFFFFFFu };  // T10.5: page of the members (| 1 << 31: and the next one); all ones = always resident
    };
    struct DagClusterGpu
    {
        Vec4 lodSphere{};      // the group that made this cluster (level 0: its own bounds, error 0)
        f32 lodError{ 0 };
        u32 triangleCount{ 0 };
        u32 level{ 0 };
        u32 generatingPage{ 0xFFFFFFFFu };  // T10.5: page of the finer group this cluster stands for (as DagGroupGpu::page)
    };
    static_assert(sizeof(DagGroupGpu) == 32 && sizeof(DagClusterGpu) == 32);

    // One level of detail: an index range into the shared index pool (referencing the
    // mesh's own vertices) plus its meshlets. lods[0] is the full-detail mesh.
    struct MeshLod
    {
        u32 firstIndex{ 0 }, indexCount{ 0 };
        u32 firstMeshlet{ 0 }, meshletCount{ 0 };
        f32 error{ 0.0f };  // geometric deviation from LOD 0 in mesh units
        u32 vertexCount{ 0 };  // T13.7: it uses none of the mesh's vertices from here on
        gfx::TlsfAllocator::Allocation indexAlloc{};
    };
    inline constexpr u32 kMaxMeshLods = 8;

    struct ClusterHierarchy;  // ClusterHierarchy.h (T10.2)
    struct ClusterPageSet;    // ClusterPages.h (T10.5)
    struct GarmentRecipe;     // Garment.h (T23.2)
    class ClusterStreamer;
    class AsyncFileReader;

    struct MeshAsset
    {
        u64 id{ 0 };
        std::string path, name;
        u32 firstVertex{ 0 }, vertexCount{ 0 };
        u32 firstIndex{ 0 }, indexCount{ 0 };
        u32 firstMeshlet{ 0 }, meshletCount{ 0 };
        std::vector<MeshLod> lods;        // [0] = full detail; GPU mesh table entry tableIndex + lod
        u32 maxMeshletCount{ 0 };         // over all LODs (visibility-bit budget per instance)
        struct Room { u32 meshlet{ 0 }, meshlets{ 0 }, vertex{ 0 }, vertices{ 0 }, triangle{ 0 }, triangles{ 0 }; } room;  // T25.3: kept for the next updateMesh()
        // T10.3: the cluster hierarchy on the GPU (dagGroupCount 0 = none): groups (+1 pseudo-group of the
        // roots), clusters and their meshlets, all contiguous.
        u32 dagGroupOffset{ 0 }, dagGroupCount{ 0 }, dagClusterOffset{ 0 }, dagMeshletOffset{ 0 }, dagClusterCount{ 0 }, dagLevel0Clusters{ 0 };
        AABB bounds{};
        Vec4 sphere{ 0, 0, 0, 0 };
        gfx::TlsfAllocator::Allocation vertexAlloc{}, indexAlloc{};
        u32 tableIndex{ 0 };
        u32 firstSkin{ kInvalidIndex };  // offset in global SkinWeight buffer (kInvalidIndex if rigid)
        bool rayOnly{ false };           // T11.1: see MeshData
        bool skinned{ false };
        bool windHierarchy{ false };     // T11.5: see MeshData
        u32 rayLod{ 0 };                 // T13.7: the level rays meet while the mesh is posed
        u64 revision{ 1 };               // incremented on updateMesh() so BLAS / caches rebuild
        std::vector<Vertex> cpuVertices; // retained for physics, terrain queries, and asset cooking
        std::vector<u32> cpuIndices;
        std::vector<MeshData::Lod> cpuLods;  // T16.2: a tree's own levels, for cooking
        std::vector<SkinWeight> cpuSkinWeights;
        std::vector<MorphTarget> morphs;  // T13.6; on the GPU by vertex in morphBuffer (Skinning.hlsl)
        gfx::BufferHandle morphBuffer{};
        f32 morphReach{ 0.0f };          // m: the furthest any vertex gets with every target at 1
        std::vector<std::pair<u32, Vec4>> jointBounds;  // skinned: per used joint the sphere (rest pose) around the vertices it moves
        std::shared_ptr<const ClusterHierarchy> clusterHierarchy;  // T10.2: from a cooked .achmesh v2 (null otherwise)
        // T10.5: a streamed mesh. The vertices, indices and LODs above are its proxy; the hierarchy's geometry lives in
        // the pages (hierarchy offsets are dwords inside a page), global pages firstPage + clusterPages/groupPages.
        std::shared_ptr<const ClusterPageSet> clusterPages;
        u32 firstPage{ 0 };
        std::string pageFile;             // the .achmesh bytes this mesh came from
        u64 pageFileOffset{ 0 }, pageFileSize{ 0 };
    };

    struct TextureAsset
    {
        u64 id{ 0 };
        std::string path, name;
        gfx::TextureHandle texture{};    // only for textures that bypass the streamer
        u32 srv{ kInvalidIndex };
        u32 streamSlot{ kInvalidIndex };  // TextureStreamer slot (cooked, streamed textures)
        u32 width{ 0 }, height{ 0 };
        bool srgb{ true };
        TextureKind kind{ TextureKind::Color };
        u64 contentHash{ 0 };             // T16.8: of the source, 0 = unknown; what is made from the picture is made again with it
        bool live{ false };               // T26.9: "live://name", drawn while the program runs (Render/LivePictures.h)
    };

    // Shading models supported by Shading.hlsli and per-model material binning.
    // Hair: strands of fur and hair cards (T13.3). Eye uses the Subsurface permutation (T13.2).
    enum class ShadingModel : i32
    {
        Standard = 0,
        ClearCoat = 1,
        Cloth = 2,
        Anisotropic = 3,
        Subsurface = 4,
        TwoSidedFoliage = 5,
        Hair = 6,
        Eye = 7,
        Count
    };

    // Built-in material binning permutations:
    //   0 = Standard (untextured), 1 = Standard (textured),
    //   2 = ClearCoat, 3 = Cloth, 4 = Anisotropic, 5 = Subsurface, 6 = TwoSidedFoliage, 7 = Hair.
    inline constexpr u32 kShadePermCount = 8;

    // Physically based metal/roughness material (glTF 2.0 compatible) with extended BRDF
    // lobes (Phase 8). Reflected, so the editor inspector edits it and it serializes cleanly.
    inline constexpr u32 kMaterialPixels = 4;
    struct MaterialAsset
    {
        std::string name{ "Material" };
        ShadingModel shadingModel{ ShadingModel::Standard };
        Vec3 baseColor{ 0.8f, 0.8f, 0.8f };
        f32 opacity{ 1.0f };
        f32 metallic{ 0.0f };
        f32 roughness{ 0.5f };
        Vec3 emissive{ 0.0f, 0.0f, 0.0f };
        f32 emissiveIntensity{ 0.0f };
        f32 normalStrength{ 1.0f };
        f32 uvScale{ 1.0f };
        // Extended BRDF lobes (Phase 8)
        f32 clearCoat{ 0.0f };                // [0, 1] clear coat weight (IOR 1.5, F0 = 0.04)
        f32 clearCoatRoughness{ 0.08f };      // [0.03, 1] clear coat roughness
        Vec3 sheenColor{ 1.0f, 1.0f, 1.0f };  // Cloth (Charlie) grazing sheen tint
        f32 sheenRoughness{ 0.5f };           // [0.05, 1] Cloth sheen roughness
        f32 anisotropy{ 0.0f };               // [-1, 1] +tangent / -bitangent stretch
        f32 anisotropyRotation{ 0.0f };       // [0, 1] tangent frame rotation in turns (0..360 deg)
        Vec3 subsurfaceColor{ 0.8f, 0.25f, 0.15f };  // Subsurface / TwoSidedFoliage tint
        f32 subsurfaceRadius{ 0.5f };         // [0, 1] wrap / transmission weight
        f32 porosity{ -1.0f };                // [-1, 1] surface porosity for T7.7 wetness (< 0 = auto from roughness & metallic)
        AssetRef baseColorTexture{};
        AssetRef normalTexture{};
        AssetRef metallicRoughnessTexture{};  // glTF: G = roughness, B = metallic
        AssetRef emissiveTexture{};
        AssetRef thicknessTexture{};          // optional R: 0 = thin/translucent, 1 = thick/opaque (falls back to shadow-map thickness)
        // T13.1: skin (shading model Subsurface). All zero = plain Subsurface.
        f32 secondLobe{ 0.0f };               // [0, 1] share of a second, sharper highlight (oil on the skin)
        f32 secondLobeRoughness{ 0.6f };      // [0.2, 1] its roughness, times the first one's
        f32 cavityStrength{ 0.0f };           // [0, 1] thickness map G (1 = open) dims highlights and light in pores and folds
        AssetRef detailNormalTexture{};       // tiled micro relief (pores)
        f32 detailNormalScale{ 40.0f };       // tiles per UV unit
        f32 detailNormalStrength{ 0.5f };     // [0, 2]
        // T13.2: eyes (shading model Eye), see Eye.hlsli. cavityStrength works here too.
        f32 irisAngle{ 25.0f };               // half angle of the iris (degrees)
        f32 irisDepth{ 0.12f };               // behind the edge of the cornea (eye radii)
        f32 limbalDarkening{ 0.6f };          // [0, 1]
        f32 corneaRoughness{ 0.04f };
        AssetRef heightTexture{};             // T8.5: optional R height (1 = top); enables parallax occlusion mapping
        f32 heightScale{ 0.03f };             // T8.5: [0, 0.2] m of relief depth at uvScale 1 (0 = no POM)
        f32 layerWeight{ 1.0f };              // T8.7: [0, 1] moss/dust/snow/detail layer weight (0 = never)
        AssetRef materialGraph{};             // optional node-based MaterialGraphAsset
        u32 flags{ 0 };                       // bit0: terrain splat, bit1: foliage wind, bit2: sharp pixels (T25.7)
        bool cutout{ false };                 // T16.7: holes where the alpha of the base colour texture is below a half; drawn from both sides
        bool translucent{ false };            // T8.3: drawn in the sorted forward translucent pass (opacity = blend weight)
        f32 refractionThickness{ 0.03f };     // T8.3: [0, 1] m, screen refraction offset = view normal * thickness / depth

        // runtime
        u64 id{ 0 };
        std::string path;
        u32 tableIndex{ 0 };
    };

    struct ImportedNode
    {
        std::string name;
        Vec3 translation{ 0, 0, 0 };
        Quat rotation{ Quat::identity() };
        Vec3 scale{ 1, 1, 1 };
        std::vector<std::pair<u64, u64>> primitives;  // (mesh id, material id)
        std::vector<u32> children;
        u64 skeletonId{ 0 };
    };

    struct ImportedScene
    {
        bool ok{ false };
        std::string error;
        std::string name;
        std::vector<ImportedNode> nodes;
        std::vector<u32> roots;
        std::vector<u64> skeletons;
        std::vector<u64> animClips;
        std::vector<u64> clipSkeletons;
        std::vector<std::string> savedAnimPaths;
        u32 meshCount{ 0 }, materialCount{ 0 }, textureCount{ 0 };
    };

    struct AssetDatabaseStats
    {
        u32 meshes{ 0 }, materials{ 0 }, textures{ 0 };
        u32 verticesUsed{ 0 }, verticesCapacity{ 0 };
        u32 indicesUsed{ 0 }, indicesCapacity{ 0 };
        u32 meshlets{ 0 };
        u32 meshLods{ 0 };  // extra LOD levels over all meshes
    };

    // ---------------------------------------------------------------------------------
    // AssetDatabase — owns meshes, textures and materials and their GPU residency.
    //
    //  * Asset ids are 64-bit hashes of a stable path ("builtin://mesh/cube",
    //    "D:/art/castle.gltf#mesh3/0"), so references survive save/load and loading a
    //    scene re-imports missing source files on demand.
    //  * All mesh geometry lives in ONE global vertex buffer + ONE index buffer, carved up
    //    with the TLSF allocator — the GPU-driven renderer draws everything with a single
    //    index buffer binding and pulls vertices bindlessly.
    // ---------------------------------------------------------------------------------
    class AssetDatabase : NonCopyable
    {
    public:
        AssetDatabase(gfx::GfxDevice& device, u32 maxVertices = 2'000'000, u32 maxIndices = 8'000'000);
        ~AssetDatabase();

        [[nodiscard]] static u64 idFromPath(std::string_view path);

        u64 addMesh(const std::string& path, const std::string& name, MeshData data, bool buildLodChain = true);
        bool updateMesh(u64 id, MeshData data, bool buildLodChain = false);
        // T16.7: off = cut-out materials are solid (--no-cutouts).
        void setCutouts(bool on) { m_cutouts = on; }
        [[nodiscard]] bool isCutout(const MaterialAsset* m) const { return m_cutouts && m && m->cutout && !m->translucent; }
        // T25.9: a mesh that will be drawn later: the renderer prepares what it needs for it, a few in each frame.
        void noteSoon(u64 mesh) { if (m_soon.size() < 16384) m_soon.push_back(mesh); }
        [[nodiscard]] u64 takeSoon() { if (m_soon.empty()) return 0; const u64 id = m_soon.back(); m_soon.pop_back(); return id; }
        gfx::TlsfAllocator::Allocation allocateDynamicVertices(u32 count);
        void freeDynamicVertices(gfx::TlsfAllocator::Allocation alloc);
        u64 addTexture(const std::string& path, const std::string& name, const u8* rgba, u32 width, u32 height, bool srgb);
        u64 addTexture(const std::string& path, const std::string& name, const u8* rgba, u32 width, u32 height, TextureKind kind,
                       u64 sourceHash);
        // Cooked + streamed texture. `produce` (decode / generate RGBA8) only runs when the
        // DerivedDataCache has no cooked file for (path, sourceHash, kind).
        using TextureProducer = std::function<bool(std::vector<u8>& rgba, u32& width, u32& height)>;
        u64 addTextureSource(const std::string& path, const std::string& name, TextureKind kind, u64 sourceHash,
                             const TextureProducer& produce);
        // T10.7: a very large opaque texture made row by row (see cookTextureTiled). Returns 0 when it is not in the
        // derived data cache and `cook` is false.
        u64 addTextureRows(const std::string& path, const std::string& name, TextureKind kind, u64 sourceHash, u32 width, u32 height,
                           const TextureRowSource& rows, bool cook);
        u64 addPakTexture(const std::string& path, const std::string& name, TextureKind kind,
                          const std::filesystem::path& file, u64 offset, u64 size);
        u64 loadTextureFile(const std::string& file, bool srgb);
        u64 loadTextureFile(const std::string& file, TextureKind kind);
        // T26.15: the file is another one now. For pictures that only interfaces show: they ask again every frame, a material keeps the old one.
        u64 reloadTextureFile(const std::string& file, bool srgb);
        u64 loadTextureMemory(const std::string& path, const std::string& name, const u8* bytes, usize size, bool srgb);
        u64 loadTextureMemory(const std::string& path, const std::string& name, const u8* bytes, usize size, TextureKind kind);
        u64 addMaterial(const std::string& path, MaterialAsset material);
        u64 createMaterial(const std::string& name);  // new user material ("project://materials/<name>")
        // T26.9: "live://name": a picture that changes while the program runs. Materials, lights and interfaces name it like any other;
        // it is black until somebody shows something. In no list and in no package. A material of the renderer's own is neither.
        u64 liveTexture(const std::string& path);
        void showLive(u64 id, u32 srv, u32 width, u32 height);  // srv kInvalidIndex: nothing any more
        u64 addOwnMaterial(const std::string& path, MaterialAsset material);

        // Phase 3 asset registration
        u64 addSkeleton(const std::string& path, SkeletonAsset skeleton);
        u64 addAnimClip(const std::string& path, AnimClipAsset clip);
        u64 addAnimGraph(const std::string& path, AnimGraphAsset graph);
        u64 addEffect(const std::string& path, EffectAsset effect);  // T25.5
        [[nodiscard]] EffectAsset* effect(u64 id);
        [[nodiscard]] const EffectAsset* effect(u64 id) const;
        [[nodiscard]] const std::vector<u64>& effects() const noexcept { return m_effectOrder; }
        [[nodiscard]] u64 effectChanges() const noexcept { return m_effectChanges; }  // goes up with every load and edit
        void effectChanged() noexcept { ++m_effectChanges; }
        u64 addSound(const std::string& path, SoundAsset sound);  // T25.6
        [[nodiscard]] SoundAsset* sound(u64 id);
        [[nodiscard]] const SoundAsset* sound(u64 id) const;
        [[nodiscard]] const std::vector<u64>& sounds() const noexcept { return m_soundOrder; }
        [[nodiscard]] u64 soundChanges() const noexcept { return m_soundChanges; }
        void soundChanged() noexcept { ++m_soundChanges; }
        u64 addSprite(const std::string& path, SpriteAsset sprite);  // T25.7
        [[nodiscard]] SpriteAsset* sprite(u64 id);
        [[nodiscard]] const SpriteAsset* sprite(u64 id) const;
        [[nodiscard]] const std::vector<u64>& sprites() const noexcept { return m_spriteOrder; }
        u64 addWeather(const std::string& path, WeatherAsset weather);  // T26.1
        [[nodiscard]] WeatherAsset* weather(u64 id);
        [[nodiscard]] const WeatherAsset* weather(u64 id) const;
        [[nodiscard]] const std::vector<u64>& weathers() const noexcept { return m_weatherOrder; }
        // As it is, without blocks: for small pictures of which every pixel counts.
        u64 addTextureUncooked(const std::string& path, const std::string& name, const u8* rgba, u32 width, u32 height, bool srgb);
        u64 addAudioClip(const std::string& path, AudioClipAsset clip);
        u64 addScript(const std::string& path, ScriptAsset script);
        u64 addPrefab(const std::string& path, PrefabAsset prefab);
        u64 addClass(const std::string& path, ClassAsset cls);
        void removeClass(u64 id);
        // T23.3: the rig of a skeleton, one each; setRig replaces it and puts its weights on the meshes, those here and those to come.
        u64 setRig(RigAsset rig);                       // the skeleton's id
        RigAsset* editRig(u64 skeleton);                // makes an empty one when there is none; then rigChanged()
        void rigChanged(u64 skeleton);                  // sockets, bodies or groups are others now
        [[nodiscard]] const RigAsset* rig(u64 skeleton) const;
        [[nodiscard]] const std::unordered_map<u64, RigAsset>& rigs() const noexcept { return m_rigs; }
        // T23.2: garment recipes (.achgarment), keyed by idFromPath(recipe.path).
        u64 setGarment(GarmentRecipe recipe);
        [[nodiscard]] const GarmentRecipe* garment(u64 id) const;
        [[nodiscard]] GarmentRecipe* editGarment(u64 id);
        [[nodiscard]] const std::vector<u64>& garments() const noexcept { return m_garmentOrder; }
        // `settled`: a stroke may change them many times; bounds, bodies and whatever else is made from them follow at the end.
        bool setSkinWeights(u64 mesh, std::span<const SkinWeight> weights, bool settled = true);
        [[nodiscard]] std::span<const SkinWeight> madeWeights(u64 mesh) const;  // as the model has them
        // Folder that relative class paths are looked for in, with a slash at the end; "" = the working folder.
        void setContentRoot(std::string root) { m_contentRoot = std::move(root); }
        [[nodiscard]] const std::string& contentRoot() const noexcept { return m_contentRoot; }
        u64 addMaterialGraph(const std::string& path, MaterialGraphAsset graph);
        u64 createMaterialGraph(const std::string& name);

        [[nodiscard]] ImportedScene importGltf(const std::string& file, const std::string& saveClipsDir = {});

        [[nodiscard]] const MeshAsset* mesh(u64 id) const;
        void setClusterHierarchy(u64 id, std::shared_ptr<const ClusterHierarchy> hierarchy);
        // T10.5: a mesh whose hierarchy streams in pages. `file` [offset, offset + size) holds its .achmesh v3 bytes, the
        // pages start at `pagesOffset` (absolute).
        u64 addStreamedMesh(const std::string& path, const std::string& name, std::shared_ptr<ClusterPageSet> set, const std::string& file,
                            u64 offset, u64 size, u64 pagesOffset);
        [[nodiscard]] MaterialAsset* material(u64 id);
        [[nodiscard]] const TextureAsset* texture(u64 id) const;
        [[nodiscard]] const SkeletonAsset* skeleton(u64 id) const;
        [[nodiscard]] const AnimClipAsset* animClip(u64 id) const;
        [[nodiscard]] AnimClipAsset* editAnimClip(u64 id);  // T22.2: the editor changes a clip in place; bakeSource counts its revision up
        [[nodiscard]] AnimGraphAsset* animGraph(u64 id);
        [[nodiscard]] const AnimGraphAsset* animGraph(u64 id) const;
        [[nodiscard]] const AudioClipAsset* audioClip(u64 id) const;
        [[nodiscard]] ScriptAsset* script(u64 id);
        [[nodiscard]] PrefabAsset* prefab(u64 id);
        [[nodiscard]] ClassAsset* entityClass(u64 id);
        [[nodiscard]] entity::ClassLibrary& classLibrary() noexcept { return *m_classLibrary; }
        [[nodiscard]] MaterialGraphAsset* materialGraph(u64 id);
        [[nodiscard]] const MaterialGraphAsset* materialGraph(u64 id) const;
        [[nodiscard]] const std::vector<u64>& meshes() const noexcept { return m_meshOrder; }
        [[nodiscard]] const std::vector<u64>& materials() const noexcept { return m_materialOrder; }
        [[nodiscard]] const std::vector<u64>& textures() const noexcept { return m_textureOrder; }
        [[nodiscard]] const std::vector<u64>& skeletons() const noexcept { return m_skeletonOrder; }
        [[nodiscard]] const std::vector<u64>& animClips() const noexcept { return m_animClipOrder; }
        [[nodiscard]] const std::vector<u64>& animGraphs() const noexcept { return m_animGraphOrder; }
        [[nodiscard]] const std::vector<u64>& audioClips() const noexcept { return m_audioOrder; }
        [[nodiscard]] const std::vector<u64>& scripts() const noexcept { return m_scriptOrder; }
        [[nodiscard]] const std::vector<u64>& prefabs() const noexcept { return m_prefabOrder; }
        [[nodiscard]] const std::vector<u64>& entityClasses() const noexcept { return m_classOrder; }
        [[nodiscard]] const std::vector<u64>& materialGraphs() const noexcept { return m_materialGraphOrder; }
        [[nodiscard]] std::string pathOf(u64 id) const;
        [[nodiscard]] std::string nameOf(u64 id) const;
        [[nodiscard]] AssetKind kindOf(u64 id) const;
        // Resolves a path to an id, importing the source file on demand.
        u64 resolve(const std::string& path, AssetKind kind);
        [[nodiscard]] const reflect::AssetResolver& resolver() const noexcept { return m_resolver; }

        // Material library persistence (user materials, edits to imported materials).
        [[nodiscard]] JsonValue serializeMaterials() const;
        void deserializeMaterials(const JsonValue& json, bool fromTexturePak = false);

        // Per-frame GPU tables (call once per frame, after edits): returns bindless SRVs.
        struct GpuTables
        {
            u32 meshTableSrv{ 0 };
            u32 materialTableSrv{ 0 };
            u32 meshletSrv{ kInvalidIndex };
            u32 meshletVertexSrv{ kInvalidIndex };
            u32 meshletTriangleSrv{ kInvalidIndex };
            u32 streamResidencySrv{ kInvalidIndex };  // per streamer slot: LOD clamp (-1 = not resident)
            u32 streamTileSrv{ kInvalidIndex };       // T10.7: textures that stream tiles
            // Material binning: material table index -> shading bin. Built-in permutations occupy
            // contiguous ranges [0, permEnd[0]), [permEnd[0], permEnd[1]), ..., [permEnd[6], permEnd[7])
            // (0=Standard untextured, 1=Standard textured, 2=ClearCoat, 3=Cloth, 4=Anisotropic,
            // 5=Subsurface, 6=TwoSidedFoliage), followed by custom MaterialGraph bins [customBinStart, materialCount).
            u32 materialBinSrv{ kInvalidIndex };
            u32 materialCount{ 0 };
            bool cutouts{ false };                    // T16.7: some material is cut out
            u32 binSplit{ 0 };
            u32 customBinStart{ 0 };
            u32 permEnd[kShadePermCount]{};
            u32 extendedBins{ 0 };
            bool layeredMaterials{ false };  // T19.1: some material has weather layers or a height map for parallax
            bool rareModels{ false };        // T19.1: some material is neither Standard nor foliage
            std::vector<std::pair<u32, u64>> customGraphBins;  // (binIndex, materialGraphId)
            // T19.1: the same bins, but Standard and foliage materials share the first one, those under fur the second (one shader has both, and a tile then
            // rarely falls into more than one bin).
            struct GroupedBins
            {
                u32 srv{ kInvalidIndex }, count{ 0 };
                u32 permEnd[kShadePermCount]{};
                std::vector<std::pair<u32, u64>> graphs;
            } grouped;
            u32 skinWeightSrv{ kInvalidIndex };
            u32 dagGroupSrv{ kInvalidIndex };    // T10.3: StructuredBuffer<DagGroupGpu>
            u32 dagMemberSrv{ kInvalidIndex };   // StructuredBuffer<uint>
            u32 dagClusterSrv{ kInvalidIndex };  // StructuredBuffer<DagClusterGpu>
            u32 clusterPoolSrv{ kInvalidIndex };       // T10.5: ByteAddressBuffer of 128 KiB page slots (kInvalidIndex = nothing streams)
            u32 clusterPageTableSrv{ kInvalidIndex };  // StructuredBuffer<uint>: slot per page, kInvalidIndex = not resident
        };
        [[nodiscard]] GpuTables buildFrameTables();

        [[nodiscard]] gfx::BufferHandle vertexBuffer() const noexcept { return m_vertexBuffer; }
        [[nodiscard]] gfx::BufferHandle indexBuffer() const noexcept { return m_indexBuffer; }
        [[nodiscard]] gfx::BufferHandle skinWeightBuffer() const noexcept { return m_skinWeightBuffer; }
        // Valid after the first buildFrameTables() that saw a mesh.
        [[nodiscard]] gfx::BufferHandle meshletBuffer() const noexcept { return m_meshletBuffer; }
        [[nodiscard]] gfx::BufferHandle meshletVertexBuffer() const noexcept { return m_meshletVertexBuffer; }
        [[nodiscard]] gfx::BufferHandle meshletTriangleBuffer() const noexcept { return m_meshletTriangleBuffer; }
        [[nodiscard]] AssetDatabaseStats stats() const;
        [[nodiscard]] std::string describeStreaming() const;  // T15.2: what was read and how long it took; empty = nothing
        [[nodiscard]] gfx::GfxDevice& device() noexcept { return m_device; }
        [[nodiscard]] AsyncFileReader& fileReader() noexcept { return *m_io; }
        [[nodiscard]] TextureStreamer& streamer() noexcept { return *m_streamer; }
        [[nodiscard]] const TextureStreamer& streamer() const noexcept { return *m_streamer; }
        [[nodiscard]] ClusterStreamer& clusterStreamer() noexcept { return *m_clusterStreamer; }
        [[nodiscard]] const ClusterStreamer& clusterStreamer() const noexcept { return *m_clusterStreamer; }

        // T10.6: octahedral impostors by (mesh, material). `file`: the .achimp the bytes came from, empty = a pak.
        bool addImpostor(const u8* bytes, usize size, const std::string& file);
        [[nodiscard]] const ImpostorAsset* impostor(u64 meshId, u64 materialId) const;
        [[nodiscard]] const std::unordered_map<u64, std::unique_ptr<ImpostorAsset>>& impostors() const noexcept { return m_impostors; }
        [[nodiscard]] u32 impostorRevision() const noexcept { return m_impostorRevision; }

        // Built-ins
        u64 cube{ 0 }, sphere{ 0 }, plane{ 0 }, cylinder{ 0 }, cone{ 0 }, torus{ 0 };
        u64 defaultMaterial{ 0 };
        u64 furMaterial{ 0 };          // T13.3: routes fur to the Hair permutation; its look comes from the FurComponent
        u64 checkerTexture{ 0 };

        [[nodiscard]] static const reflect::TypeInfo& materialType();

    private:
        std::vector<u64> m_soon;
        void createBuiltins();
        void buildMeshlets(const MeshAsset& mesh, const MeshData& data, const std::vector<u32>& indices, u32& firstMeshlet, u32& meshletCount);
        void buildLods(MeshAsset& mesh, const MeshData& data);
        bool addLod(MeshAsset& mesh, const MeshData& data, const std::vector<u32>& indices, f32 error);
        void uploadMeshlets();
        void uploadClusterDag();
        void registerHierarchy(MeshAsset& m, const ClusterHierarchy& h);
        void uploadSkinWeights();
        void uploadMorphs(MeshAsset& m);  // T13.6
        u64 registerStreamed(u64 id, const std::string& path, const std::string& name, TextureKind kind, const std::filesystem::path& cooked, u64 offset = 0, u64 size = 0);

        gfx::GfxDevice& m_device;
        std::unique_ptr<AsyncFileReader> m_io;  // one IO thread for both streamers
        std::unique_ptr<TextureStreamer> m_streamer;
        std::unique_ptr<ClusterStreamer> m_clusterStreamer;
        void growVertexPool();  // T13.7: poses of last frame found no room
        [[nodiscard]] gfx::TlsfAllocator::Allocation allocateIndices(usize count);  // T16.8: grows the pool when it is full
        u64 m_verticesWanted{ 0 };
        bool m_vertexPoolFull{ false };
        gfx::BufferHandle m_vertexBuffer{}, m_indexBuffer{};
        std::vector<SkinWeight> m_skinWeights;
        gfx::BufferHandle m_skinWeightBuffer{};
        bool m_skinWeightsDirty{ false };
        u32 m_skinDirtyFrom{ ~0u }, m_skinDirtyTo{ 0 };             // T23.3: what of m_skinWeights changed
        void putRigWeights(const RigAsset& rig, MeshAsset& mesh, bool settled);
        void noteSkinDirty(u32 first, u32 count);
        std::unordered_map<u64, RigAsset> m_rigs;                   // by skeleton
        std::unordered_map<u64, std::unique_ptr<GarmentRecipe>> m_garments;  // T23.2: by recipe path id
        std::vector<u64> m_garmentOrder;
        u64 m_garmentRevision{ 0 };
        std::unordered_map<u64, std::vector<SkinWeight>> m_madeWeights;  // of meshes whose weights were changed
        u64 m_rigRevision{ 0 };
        std::vector<Meshlet> m_meshlets;
        std::vector<u32> m_meshletVertices, m_meshletTriangles;
        gfx::BufferHandle m_meshletBuffer{}, m_meshletVertexBuffer{}, m_meshletTriangleBuffer{};
        bool m_meshletsDirty{ false };
        std::vector<DagGroupGpu> m_dagGroups;
        std::vector<u32> m_dagMembers;
        std::vector<DagClusterGpu> m_dagClusters;
        gfx::BufferHandle m_dagGroupBuffer{}, m_dagMemberBuffer{}, m_dagClusterBuffer{};
        bool m_dagDirty{ false };
        bool m_cutouts{ true };
        gfx::TlsfAllocator m_vertexAlloc, m_indexAlloc;

        std::unordered_map<u64, std::unique_ptr<MeshAsset>> m_meshes;
        std::unordered_map<u64, std::unique_ptr<MaterialAsset>> m_materials;
        std::unordered_map<u64, std::unique_ptr<TextureAsset>> m_textures;
        std::unordered_map<u64, std::unique_ptr<SkeletonAsset>> m_skeletons;
        std::unordered_map<u64, std::unique_ptr<AnimClipAsset>> m_animClips;
        std::unordered_map<u64, std::unique_ptr<AnimGraphAsset>> m_animGraphs;
        std::unordered_map<u64, std::unique_ptr<EffectAsset>> m_effects;
        std::vector<u64> m_effectOrder;
        u64 m_effectChanges{ 1 };
        std::unordered_map<u64, std::unique_ptr<SoundAsset>> m_sounds;
        std::vector<u64> m_soundOrder;
        u64 m_soundChanges{ 1 };
        std::unordered_map<u64, std::unique_ptr<SpriteAsset>> m_sprites;
        std::vector<u64> m_spriteOrder;
        std::unordered_map<u64, std::unique_ptr<WeatherAsset>> m_weathers;  // T26.1
        std::vector<u64> m_weatherOrder;
        std::unordered_map<u64, std::unique_ptr<AudioClipAsset>> m_audioClips;
        std::unordered_map<u64, std::unique_ptr<ScriptAsset>> m_scripts;
        std::unordered_map<u64, std::unique_ptr<PrefabAsset>> m_prefabs;
        std::unordered_map<u64, std::unique_ptr<ClassAsset>> m_entityClasses;
        std::vector<u64> m_classOrder;
        std::string m_contentRoot;
        std::unique_ptr<entity::ClassLibrary> m_classLibrary;
        std::unordered_map<u64, std::unique_ptr<MaterialGraphAsset>> m_materialGraphs;
        std::unordered_map<u64, std::unique_ptr<ImpostorAsset>> m_impostors;
        u32 m_impostorRevision{ 0 };  // counts registrations
        std::vector<u64> m_meshOrder, m_materialOrder, m_textureOrder;
        std::vector<u64> m_ownMaterials, m_tableOrder;  // T26.9: materials in no list; all of them as they are in the table
        u32 m_liveNothing{ kInvalidIndex };
        std::vector<u64> m_skeletonOrder, m_animClipOrder, m_animGraphOrder, m_audioOrder, m_scriptOrder, m_prefabOrder, m_materialGraphOrder;
        std::unordered_map<std::string, bool> m_importedFiles;
        reflect::AssetResolver m_resolver;
    };

    // Geometry helpers (used by importers and primitives).
    void computeNormals(MeshData& m);
    void computeTangents(MeshData& m);
    void fixWindingToNormals(MeshData& m);  // makes front faces clockwise (D3D default)

    namespace primitives
    {
        MeshData cube();
        MeshData sphere(u32 slices = 48, u32 stacks = 32);
        MeshData plane(u32 subdivisions = 1);
        MeshData cylinder(u32 slices = 48);
        MeshData cone(u32 slices = 48);
        MeshData torus(f32 major = 0.35f, f32 minor = 0.15f, u32 rings = 64, u32 sides = 24);
        // T10.2 test mesh: a closed, bumpy cube-sphere (12 n^2 triangles, ~1.6 m tall). Each cube face has its own
        // vertices, so the face edges are UV seams with identical positions.
        MeshData sculpture(u32 n, u32 seed = 0);  // other seeds: other shapes (T10.5)
    }

    // Image decoding (WIC) into RGBA8.
    bool decodeImageFile(const std::string& file, std::vector<u8>& rgba, u32& width, u32& height);
    bool decodeImageMemory(const u8* bytes, usize size, std::vector<u8>& rgba, u32& width, u32& height);
    // T16.8: a square height map: grey pictures (16 bit PNG or TIFF; 8 bits leave steps) or headerless little-endian .r16 / .raw.
    bool decodeHeightFile(const std::string& file, std::vector<u16>& heights, u32& side);
}

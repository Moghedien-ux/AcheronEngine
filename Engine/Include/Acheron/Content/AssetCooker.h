#pragma once
// =====================================================================================
// AssetCooker — binary cooked asset pipeline (.achmesh, .achpak archives) for fast
// runtime loading without runtime simplification or asset-import overhead.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/ClusterHierarchy.h>
#include <Acheron/World/Scene.h>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::content
{
    enum class PakEntryKind : u8
    {
        SceneJson = 1,
        MaterialsJson,
        MaterialGraphsJson,
        CookedMesh,
        Skeleton,
        AnimClip,
        AudioClip,
        Script,
        Prefab,
        Impostor,  // T10.6: .achimp
        CookedTexture,  // T15.7: ATEX, mips on 4 KiB boundaries; flags = TextureKind
        EntityClass,    // T21.1: .achclass
        Project,        // T21.7: Game.achgame
        Rig,            // T23.3: .achrig without its weights: the cooked meshes have them
        AnimGraph,       // T22.4: .achanimgraph
        Garment,        // T23.2: .achgarment clothing recipe
        Effect,         // T25.5: .achfx
        Sound,          // T25.6: .achsound, .achmusic, .achmix
        Sprite,         // T25.7: .achsprite and the files of its images
        Weather,        // T26.1: .achweather
        LightProfile,   // T26.8: .ies
        PackageInfo     // T26.14: which package this is, or which one it belongs to
    };

    struct PakTocEntry
    {
        u64 pathHash{ 0 };
        PakEntryKind kind{ PakEntryKind::SceneJson };
        u32 flags{ 0 };
        u64 offset{ 0 };
        u64 size{ 0 };
        std::string path;
        std::string name;
        u32 file{ 0 };  // T26.14: of PakReader::files(); not stored
    };

    // T26.14: a package on top of a package. A patch holds what changed since a certain build and belongs to that one only; an add-on holds
    // what is new, and belongs to the game. Docs/Gameplay/Phase26.md, section T26.14.
    enum class PackageKind : u8 { Game, Patch, AddOn };
    struct PackageInfo
    {
        PackageKind kind{ PackageKind::Game };
        std::string game, name;            // of the project; of the add-on
        u64 build{ 0 }, of{ 0 };           // this one; the one it was made for
        u32 version{ 0 };                  // of a patch: the highest one counts
        std::vector<std::string> removed;  // "kind path" that a patch takes away
        std::vector<std::string> levels;   // that it brings
        [[nodiscard]] JsonValue toJson() const;
        void fromJson(const JsonValue& json);
    };
    struct PartStats { u32 same{ 0 }, changed{ 0 }, added{ 0 }, removed{ 0 }; u64 bytes{ 0 }; std::vector<std::string> left; };  // left: changed things of the game that an add-on can not bring
    // Out of the package a game was given out as and one of today: only what differs. The kind and the name are those of `info`; the rest is filled in.
    bool writePart(const std::string& given, const std::string& today, const std::string& out, PackageInfo& info, JobSystem* jobs, bool compress, PartStats& stats, std::string& error);

    struct CookStats
    {
        u32 meshes{ 0 };
        u32 skeletons{ 0 };
        u32 animClips{ 0 };
        u32 animGraphs{ 0 };
        u32 audioClips{ 0 };
        u32 scripts{ 0 };
        u32 prefabs{ 0 };
        u32 classes{ 0 };
        u32 materialGraphs{ 0 };
        u32 materials{ 0 };
        std::vector<std::string> films;  // T26.9: that the project names; they lie beside the pak, so that they can be read while they play
        u64 totalPakBytes{ 0 }, uncompressedBytes{ 0 };
        f64 elapsedMs{ 0.0 };
        u32 clusterHierarchies{ 0 };  // T10.2: meshes cooked with a cluster DAG
        u32 hierarchyClusters{ 0 };
        u32 streamedMeshes{ 0 };      // T10.5: of those, meshes stored in streaming pages (.achmesh v3)
        f64 hierarchyMs{ 0.0 };
        u32 impostors{ 0 };           // T10.6
    };

    struct CookOptions
    {
        bool clusterHierarchies{ true };  // T10.2: build and store the cluster DAG of rigid meshes (RenderSettings::cookClusterHierarchies)
        bool clusterStreaming{ true };    // T10.5: store large hierarchies in streaming pages (.achmesh v3)
        u32 minStreamPages{ 16 };         // from this many 128 KiB pages on
        bool pakTextures{ true };
        bool compress{ true };            // T15.2: the pak becomes a block file (Storage.h)
        // T21.7: scenes besides the first one. What they use has to be loaded already.
        struct Level { std::string path; const world::Scene* scene; };
        std::vector<Level> levels;
        std::string startLevel;  // the path of the first one; saved games know it by that
        std::string project;     // the text of Game.achgame
        std::string game;        // T26.14: its name
        bool leaves{ false };    // T16.7: this mesh is foliage (buildClusterHierarchy)
    };

    // Serializes a MeshAsset to binary .achmesh bytes. Version 2 (T10.2): vertices, indices, skin weights and, for
    // rigid meshes, the cluster hierarchy (built here unless the mesh already has one or options turn it off).
    // Version 3 (T10.5): a large rigid mesh in streaming pages (ClusterPages.h) with a coarse proxy mesh.
    [[nodiscard]] std::vector<u8> cookMeshBinary(const MeshAsset& mesh, const CookOptions& options = {}, CookStats* stats = nullptr);

    // Parses .achmesh bytes (version 1 or 2) without touching the GPU. `hierarchy` may be null.
    bool parseCookedMesh(const u8* bytes, usize size, MeshData& outMesh, std::vector<SkinWeight>& outSkin, ClusterHierarchy* hierarchy);

    // `--cluster-test n [file]`: builds the hierarchy of primitives::sculpture(n) (12 n^2 triangles), validates it,
    // round-trips it through .achmesh v2 (and writes the file if given). Returns 0 when everything passes.
    int runClusterHierarchyTest(u32 n, const std::string& outFile);

    // Builds and validates the hierarchy of a mesh; false (and a line in `report`) when it fails.
    bool checkClusterHierarchy(const std::string& name, const MeshData& mesh, std::string& report);
    // The same for the built-in primitives and a small sculpture (cube, UV sphere with poles, open plane, ...).
    u32 checkPrimitiveClusterHierarchies(u32& checked, std::string& report);

    // Deserializes binary .achmesh bytes and uploads directly into AssetDatabase (no runtime QEM simplification).
    u64 loadCookedMeshBinary(AssetDatabase& assets, const std::string& path, const std::string& name, const u8* bytes, usize size);
    // The same from a byte range of a file. A streamed mesh (version 3) only reads its head; the pages stream from the file.
    u64 loadCookedMeshFile(AssetDatabase& assets, const std::string& path, const std::string& name, const std::string& file, u64 offset, u64 size);

    // Builds the hierarchy and pages of `mesh` and writes them as an .achmesh v3 file (atomically, via a temp file).
    bool cookStreamedMeshFile(const MeshData& mesh, const std::filesystem::path& file, bool leaves = false);

    class PakWriter
    {
    public:
        // Cooks the scene and all registered project/runtime assets into a single binary .achpak archive.
        static bool cookProject(const world::Scene& scene, AssetDatabase& assets,
                                const std::string& pakPath, CookStats& outStats, std::string& outError, const CookOptions& options = {});
    };

    class PakReader
    {
    public:
        bool open(const std::string& pakPath, std::string& outError);
        // T26.14: before mounting. What it holds takes the place of what has the same path. False: it does not belong to this package.
        bool add(const std::string& partPath, std::string& outError);
        void addParts(const std::string& folder);  // of the game: Data/*.achpatch (the newest that fits), then AddOns/*.achaddon
        [[nodiscard]] const PackageInfo& info() const noexcept { return m_info; }
        [[nodiscard]] const std::vector<PackageInfo>& parts() const noexcept { return m_parts; }
        [[nodiscard]] bool isOpen() const noexcept { return !m_entries.empty(); }
        [[nodiscard]] const std::vector<PakTocEntry>& entries() const noexcept { return m_entries; }

        bool readEntryBytes(const PakTocEntry& entry, std::vector<u8>& outBytes) const;

        // Mounts all cooked assets from the .achpak into `assets` and loads the packaged scene.
        bool mountAndLoadScene(world::Scene& scene, AssetDatabase& assets, std::string& outError, JsonValue* outDocument = nullptr) const;  // outDocument: what the scene was made from
        // T21.7: another level, after mounting. Empty when there is none.
        [[nodiscard]] std::optional<JsonValue> levelDocument(const std::string& path) const;
        [[nodiscard]] std::string startLevel() const;
        [[nodiscard]] std::optional<JsonValue> project() const;

    private:
        std::vector<std::string> m_files;  // the package, then the parts
        std::vector<PakTocEntry> m_entries;
        PackageInfo m_info;
        std::vector<PackageInfo> m_parts;
    };

    [[nodiscard]] std::string checkParts(AssetDatabase& assets, JobSystem* jobs);  // self-test, empty = passed
}

#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Scene/Scene.h>
#include <filesystem>
#include <string>
#include <vector>

namespace acheron
{
    enum class ContentAssetKind : u8
    {
        Folder = 0,
        Scene,
        Script,
        Material,
        Prefab,
        Conduit,
        PrismShader,
        Mesh,
        Texture,
        CppSource,
        Project,
        Unknown
    };

    struct ContentEntry
    {
        std::string name;
        std::string fullPath;
        std::string relativePath;
        ContentAssetKind kind{ ContentAssetKind::Unknown };
        u64 sizeBytes{ 0 };
    };

    struct ProjectInfo
    {
        std::string name{ "CitadelProject" };
        std::string version{ "1.0.0" };
        std::string startupScene{ "Content/Realms/CitadelHighland.achscene" };
        std::filesystem::path rootDir;
        std::filesystem::path contentDir;
        std::filesystem::path scriptsDir;
        std::filesystem::path materialsDir;
        std::filesystem::path prefabsDir;
        std::filesystem::path conduitsDir;
        std::filesystem::path shadersDir;
        std::filesystem::path realmsDir;
        std::filesystem::path sourceDir;
    };

    class ProjectManager final
    {
    public:
        ProjectManager() = default;

        // Initializes or opens Projects/CitadelProject and seeds starter scripts, materials & prefabs
        Result<void> initializeDefaultWorkspace(const std::filesystem::path& baseDir = {});
        Result<void> openProject(const std::filesystem::path& projectRoot);

        [[nodiscard]] const ProjectInfo& info() const noexcept { return m_info; }
        [[nodiscard]] bool isOpen() const noexcept { return !m_info.rootDir.empty(); }

        // Content Browser file & folder queries
        [[nodiscard]] std::vector<ContentEntry> listDirectory(const std::filesystem::path& dir) const;
        [[nodiscard]] std::vector<ContentEntry> listFilesWithExtension(const std::string& extLower) const;
        [[nodiscard]] static ContentAssetKind classifyPath(const std::filesystem::path& p);
        [[nodiscard]] static const char* assetKindLabel(ContentAssetKind kind) noexcept;

        // File & Folder authoring operations
        Result<std::filesystem::path> createFolder(const std::filesystem::path& parentDir, const std::string& folderName);
        Result<std::filesystem::path> createScript(const std::filesystem::path& dir, const std::string& baseName, const std::string& sourceOverride = {});
        Result<void> renameEntry(const std::filesystem::path& oldPath, const std::string& newName);
        Result<void> deleteEntry(const std::filesystem::path& targetPath);
        Result<std::filesystem::path> importExternalFile(const std::filesystem::path& sourceFile, const std::filesystem::path& destDir);
        void revealInExplorer(const std::filesystem::path& targetPath) const;

        [[nodiscard]] Result<std::string> readTextFile(const std::filesystem::path& filePath) const;
        Result<void> writeTextFile(const std::filesystem::path& filePath, const std::string& content) const;

        // Material Asset Files (.achmat)
        Result<void> saveMaterialAsset(const Material& material, const std::filesystem::path& filePath) const;
        Result<MaterialHandle> loadMaterialAsset(const std::filesystem::path& filePath, AssetManager& assets) const;

        // Prefab Asset Files (.achprefab)
        Result<void> saveEntityAsPrefab(
            const Scene& scene,
            const AssetManager& assets,
            ecs::EntityId rootEntity,
            const std::filesystem::path& filePath) const;

        Result<ecs::EntityId> instantiatePrefab(
            const std::filesystem::path& filePath,
            Scene& scene,
            AssetManager& assets,
            const Vec3& spawnPosition) const;

        // Standalone Game Build Packager (executable + shaders + content + LaunchGame.bat)
        Result<std::string> packageStandaloneGame(
            const std::filesystem::path& outputDir,
            const Scene& scene,
            const AssetManager& assets) const;

        // Utility path resolver (resolves project-relative paths like "Content/Scripts/Foo.achs")
        [[nodiscard]] std::filesystem::path resolvePath(const std::string& pathOrRelative) const;
        [[nodiscard]] std::string makeProjectRelative(const std::filesystem::path& absolutePath) const;

    private:
        void seedStarterAssets();

        ProjectInfo m_info{};
    };
}

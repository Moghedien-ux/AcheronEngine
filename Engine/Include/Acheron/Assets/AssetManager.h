#pragma once

#include <Acheron/Animation/Animation.h>
#include <Acheron/Assets/GltfLoader.h>
#include <Acheron/Assets/Material.h>
#include <Acheron/Assets/Mesh.h>
#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    enum class ProceduralTexturePattern : u8
    {
        StudioGrid = 0,
        Brick,
        BrushedMetal,
        CarbonFiber,
        WoodPlanks,
        MarbleVeins,
        HexTechPanel,
        Checkerboard,
        PlasmaMarble
    };

    struct ProceduralTextureRecipe
    {
        std::string name{ "CustomTex" };
        ProceduralTexturePattern pattern{ ProceduralTexturePattern::HexTechPanel };
        Vec3 primaryColor{ 0.16f, 0.22f, 0.30f };
        Vec3 secondaryColor{ 0.14f, 0.78f, 0.92f };
        f32 scale{ 4.0f };
        f32 bumpStrength{ 3.5f };
        u32 resolution{ 256 };
    };

    class AssetManager final : NonCopyable
    {
    public:
        explicit AssetManager(rhi::D3D12Device& device);
        ~AssetManager() = default;

        void initializeBuiltins();

        // Meshes & Multi-format Importers (glTF 2.0 / GLB + Wavefront OBJ)
        MeshHandle registerMesh(std::unique_ptr<Mesh> mesh);
        Result<MeshHandle> loadObjMesh(const std::string& filePath);
        Result<ObjImportResult> loadObjAsset(const std::string& filePath);
        Result<GltfImportResult> loadGltfAsset(const std::string& filePath);
        [[nodiscard]] MeshHandle findMesh(const std::string& name) const;
        [[nodiscard]] Mesh* getMesh(MeshHandle handle);
        [[nodiscard]] const Mesh* getMesh(MeshHandle handle) const;
        [[nodiscard]] std::vector<std::string> listMeshNames() const;

        // Textures & Live Procedural Texture Baker
        TextureHandle registerTexture(const std::string& name, rhi::GpuTexture tex);
        Result<TextureHandle> loadTextureFromFile(const std::string& filePath, bool srgb = true);
        Result<TextureHandle> loadTextureFromMemory(const std::string& name, const u8* bytes, usize byteCount, bool srgb = true);
        TextureHandle createTextureFromRGBA8(const std::string& name, u32 width, u32 height, const u8* rgba8Pixels, bool srgb = false);
        // Returns { albedoHandle, normalHandle }
        std::pair<TextureHandle, TextureHandle> bakeProceduralTexture(const ProceduralTextureRecipe& recipe);
        [[nodiscard]] TextureHandle findTexture(const std::string& name) const;
        [[nodiscard]] const rhi::GpuTexture* getTexture(TextureHandle handle) const;
        [[nodiscard]] u32 bindlessIndexOf(TextureHandle handle, u32 fallbackIndex = 0) const;
        [[nodiscard]] std::vector<std::string> listTextureNames() const;

        // Materials
        MaterialHandle createMaterial(Material mat);
        MaterialHandle cloneMaterial(MaterialHandle src, const std::string& newName);
        [[nodiscard]] MaterialHandle findMaterial(const std::string& name) const;
        [[nodiscard]] Material* getMaterial(MaterialHandle handle);
        [[nodiscard]] const Material* getMaterial(MaterialHandle handle) const;
        [[nodiscard]] std::vector<std::string> listMaterialNames() const;

        // Skeletons & Animation Clips
        SkeletonHandle registerSkeleton(std::unique_ptr<Skeleton> skeleton);
        [[nodiscard]] SkeletonHandle findSkeleton(const std::string& name) const;
        [[nodiscard]] const Skeleton* getSkeleton(SkeletonHandle handle) const;
        [[nodiscard]] std::vector<std::string> listSkeletonNames() const;

        AnimationClipHandle registerAnimationClip(std::unique_ptr<AnimationClip> clip);
        [[nodiscard]] AnimationClipHandle findAnimationClip(const std::string& name) const;
        [[nodiscard]] const AnimationClip* getAnimationClip(AnimationClipHandle handle) const;
        [[nodiscard]] std::vector<std::string> listAnimationClipNames() const;

        [[nodiscard]] TextureHandle whiteTexture() const noexcept { return m_whiteTex; }
        [[nodiscard]] TextureHandle flatNormalTexture() const noexcept { return m_flatNormalTex; }

    private:
        void generateProceduralTextures();
        void createDefaultMaterials();

        rhi::D3D12Device& m_device;

        std::vector<std::unique_ptr<Mesh>> m_meshes;
        std::unordered_map<std::string, MeshHandle> m_meshByName;

        std::vector<rhi::GpuTexture> m_textures;
        std::vector<std::string> m_textureNames;
        std::unordered_map<std::string, TextureHandle> m_texByName;

        std::vector<Material> m_materials;
        std::unordered_map<std::string, MaterialHandle> m_matByName;

        std::vector<std::unique_ptr<Skeleton>> m_skeletons;
        std::unordered_map<std::string, SkeletonHandle> m_skelByName;

        std::vector<std::unique_ptr<AnimationClip>> m_clips;
        std::unordered_map<std::string, AnimationClipHandle> m_clipByName;

        TextureHandle m_whiteTex{};
        TextureHandle m_flatNormalTex{};
    };
}

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/Audio/Clip.h>
#include <Acheron/Audio/Sounds.h>
#include <Acheron/World/Sprites.h>
#include <Acheron/World/WeatherKind.h>
#include <Acheron/World/LightPattern.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/TreeGenerator.h>
#include <Acheron/Content/ImpostorAsset.h>
#include <Acheron/Content/MeshSimplifier.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Content/ClusterPages.h>
#include <Acheron/Content/ClusterStreamer.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/Core/Logger.h>
#include <DirectXPackedVector.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <format>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace acheron::content
{
    namespace
    {
        // Matches Shaders/World/WorldShared.hlsli
        std::vector<std::pair<u32, Vec4>> jointBounds(std::span<const Vertex> vertices, std::span<const SkinWeight> skinWeights)
        {
            std::vector<AABB> box;
            std::vector<f32> r2;
            const auto each = [&](auto&& use) {
                for (usize i = 0; i < vertices.size(); ++i)
                    for (u32 k = 0; k < 4; ++k)
                        if (skinWeights[i].weights[k] > 0.0f) use(skinWeights[i].joints[k], vertices[i].position);
            };
            each([&](u32 j, const Vec3& p) {
                if (j >= box.size()) { box.resize(j + 1); r2.resize(j + 1, -1.0f); }
                box[j].expand(p);
            });
            each([&](u32 j, const Vec3& p) { r2[j] = (std::max)(r2[j], (p - box[j].center()).lengthSq()); });
            std::vector<std::pair<u32, Vec4>> out;
            for (u32 j = 0; j < box.size(); ++j) if (r2[j] >= 0.0f) out.emplace_back(j, Vec4(box[j].center(), std::sqrt(r2[j])));
            return out;
        }

        struct GpuMesh
        {
            u32 indexCount, firstIndex, baseVertex, meshletCount;
            Vec4 sphere;
            u32 meshletOffset, vertexCount, pad[2];
            u32 dag[4];  // T10.3: first group, group count (0 = no hierarchy), first cluster, first meshlet
        };
        struct GpuMaterial
        {
            Vec4 baseColor;
            f32 metallic, roughness, normalStrength, uvScale;
            Vec3 emissive;
            u32 baseColorTex;
            u32 normalTex, mrTex, emissiveTex, flags;  // bits 0..7 material flags, bits 8..11 ShadingModel
            u32 baseColorSlot, normalSlot, mrSlot, emissiveSlot;  // TextureStreamer slots (feedback + LOD clamp)
            // Extended BRDF parameters (Phase 8, bytes 80..143; untouched by Standard materials)
            u32 shadingModel;
            f32 clearCoat, clearCoatRoughness, anisotropy;
            Vec3 sheenColor;
            f32 sheenRoughness;
            Vec3 subsurfaceColor;
            f32 subsurfaceRadius;
            f32 anisotropyRotation, porosity;
            u32 thicknessTex, thicknessSlot;
            u32 heightTex, heightSlot;  // T8.5 parallax occlusion (bytes 144..159)
            f32 heightScale, layerWeight;  // T8.7
        };
        static_assert(sizeof(GpuMesh) == 64);

        constexpr u32 kMeshletMaxVertices  = 64;
        constexpr u32 kMeshletMaxTriangles = 124;
        static_assert(sizeof(GpuMaterial) == 160);

        f32 srgbToLinear(f32 c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
        f32 linearToSrgb(f32 c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }
    }

    const reflect::TypeInfo& AssetDatabase::materialType()
    {
        static const reflect::TypeInfo* t = [] {
            reflect::TypeBuilder<MaterialAsset> b("MaterialAsset", "Material");
            b.field("name", &MaterialAsset::name, "Name")
            .field("shadingModel", &MaterialAsset::shadingModel, "Shading Model")
                .enumNames({ "Standard", "ClearCoat", "Cloth", "Anisotropic", "Subsurface", "TwoSidedFoliage", "Hair", "Eye" })
                .tooltip("BRDF lobe set used for surface shading (Hair: tangents along the strands)")
            .field("baseColor", &MaterialAsset::baseColor, "Base Color").color()
            .field("opacity", &MaterialAsset::opacity, "Opacity").range(0.0f, 1.0f).speed(0.005f)
            .field("metallic", &MaterialAsset::metallic, "Metallic").range(0.0f, 1.0f).speed(0.005f)
            .field("roughness", &MaterialAsset::roughness, "Roughness").range(0.02f, 1.0f).speed(0.005f)
            .field("emissive", &MaterialAsset::emissive, "Emissive").color()
            .field("emissiveIntensity", &MaterialAsset::emissiveIntensity, "Emissive Intensity").range(0.0f, 1000.0f)
            .field("normalStrength", &MaterialAsset::normalStrength, "Normal Strength").range(0.0f, 4.0f).speed(0.01f)
            .field("uvScale", &MaterialAsset::uvScale, "UV Scale").range(0.01f, 100.0f).speed(0.01f)
            .field("clearCoat", &MaterialAsset::clearCoat, "Clear Coat").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("Clear coat layer weight (IOR 1.5, Fresnel-attenuates the base layer)")
            .field("clearCoatRoughness", &MaterialAsset::clearCoatRoughness, "Clear Coat Roughness").range(0.03f, 1.0f).speed(0.005f)
            .field("sheenColor", &MaterialAsset::sheenColor, "Sheen Color").color()
                .tooltip("Cloth grazing sheen tint (Charlie distribution + Ashikhmin visibility)")
            .field("sheenRoughness", &MaterialAsset::sheenRoughness, "Sheen Roughness").range(0.05f, 1.0f).speed(0.005f)
            .field("anisotropy", &MaterialAsset::anisotropy, "Anisotropy").range(-1.0f, 1.0f).speed(0.01f)
                .tooltip("Anisotropic GGX stretch (+1 along tangent, -1 along bitangent)")
            .field("anisotropyRotation", &MaterialAsset::anisotropyRotation, "Anisotropy Rotation").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("Tangent frame rotation in turns (0..1 = 0..360 deg)")
            .field("subsurfaceColor", &MaterialAsset::subsurfaceColor, "Subsurface Color").color()
                .tooltip("Subsurface scatter / foliage transmission tint")
            .field("subsurfaceRadius", &MaterialAsset::subsurfaceRadius, "Subsurface Radius").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("Wrapped diffuse / transmission weight for Subsurface and TwoSidedFoliage")
            .field("porosity", &MaterialAsset::porosity, "Porosity").range(-1.0f, 1.0f).speed(0.005f)
                .tooltip("T7.7 wetness porosity: -1 = auto from roughness & metallic, 0 = non-porous, 1 = very porous")
            .field("baseColorTexture", &MaterialAsset::baseColorTexture, "Base Color Map").asset(AssetKind::Texture)
            .field("normalTexture", &MaterialAsset::normalTexture, "Normal Map").asset(AssetKind::Texture)
            .field("metallicRoughnessTexture", &MaterialAsset::metallicRoughnessTexture, "Metal/Rough Map").asset(AssetKind::Texture)
            .field("emissiveTexture", &MaterialAsset::emissiveTexture, "Emissive Map").asset(AssetKind::Texture)
            .field("thicknessTexture", &MaterialAsset::thicknessTexture, "Thickness Map").asset(AssetKind::Texture)
                .tooltip("Optional thickness map (R: 0 = thin/translucent, 1 = thick/opaque). When unassigned, thin-object transmission uses sun shadow-map thickness.")
            .field("secondLobe", &MaterialAsset::secondLobe, "Skin Second Highlight").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("T13.1, Subsurface only: share of a second, sharper highlight (the oil film on skin). 0 = one highlight")
            .field("secondLobeRoughness", &MaterialAsset::secondLobeRoughness, "Second Highlight Roughness").range(0.2f, 1.0f).speed(0.005f)
                .tooltip("Roughness of the second highlight, as a factor on Roughness")
            .field("cavityStrength", &MaterialAsset::cavityStrength, "Cavity Strength").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("T13.1, Subsurface only: how much the G channel of the Thickness Map (1 = open) keeps light and highlights out of pores and folds")
            .field("detailNormalTexture", &MaterialAsset::detailNormalTexture, "Detail Normal Map").asset(AssetKind::Texture)
                .tooltip("T13.1, Subsurface only: small tiling normal map (pores) on top of the Normal Map")
            .field("detailNormalScale", &MaterialAsset::detailNormalScale, "Detail Tiling").range(0.01f, 1000.0f).speed(0.5f)
                .tooltip("Repeats of the detail normal map per UV unit")
            .field("detailNormalStrength", &MaterialAsset::detailNormalStrength, "Detail Strength").range(0.0f, 2.0f).speed(0.01f)
            .field("irisAngle", &MaterialAsset::irisAngle, "Iris Angle").range(5.0f, 60.0f).speed(0.1f)
                .tooltip("T13.2, Eye only: half angle of the iris seen from the centre of the eyeball, in degrees. UVs: 0.5 + 0.5 x angle from the front / 180 deg")
            .field("irisDepth", &MaterialAsset::irisDepth, "Iris Depth").range(0.0f, 0.5f).speed(0.002f)
                .tooltip("Eye only: how far the iris lies behind the edge of the cornea, in eye radii")
            .field("limbalDarkening", &MaterialAsset::limbalDarkening, "Limbal Darkening").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("Eye only: dark ring where the cornea meets the white of the eye")
            .field("corneaRoughness", &MaterialAsset::corneaRoughness, "Cornea Roughness").range(0.03f, 1.0f).speed(0.002f)
                .tooltip("Eye only: roughness over the iris; Roughness is that of the white of the eye")
            .field("heightTexture", &MaterialAsset::heightTexture, "Height Map").asset(AssetKind::Texture)
                .tooltip("Optional height map (R: 1 = top). Enables parallax occlusion mapping within 12 m (T8.5)")
            .field("heightScale", &MaterialAsset::heightScale, "Height Scale").range(0.0f, 0.2f).speed(0.001f)
                .tooltip("Parallax relief depth in metres at UV Scale 1 (0 = no POM)")
            .field("layerWeight", &MaterialAsset::layerWeight, "Weather Layers").range(0.0f, 1.0f).speed(0.005f)
                .tooltip("T8.7: how much the global moss/dust/snow amounts and the world-space detail layer apply to this material (0 = never)")
            .field("materialGraph", &MaterialAsset::materialGraph, "Material Graph").asset(AssetKind::MaterialGraph)
            .field("flags", &MaterialAsset::flags, "Shading Flags")
            .field("cutout", &MaterialAsset::cutout, "Cut Out")
                .tooltip("T16.7: leaves, grass cards, torn cloth: holes where the alpha of the base colour texture is below a half. Such a surface shows both its sides")
            .field("translucent", &MaterialAsset::translucent, "Translucent")
                .tooltip("Draw in the sorted forward translucent pass after fog/clouds (blend by Opacity) instead of the opaque pass")
            .field("refractionThickness", &MaterialAsset::refractionThickness, "Refraction Thickness").range(0.0f, 1.0f).speed(0.001f)
                .tooltip("Translucent only: metres of screen-space refraction offset along the view normal (0 = no bending). Roughness blurs via the scene-colour mip chain.");
            return &b.type();
        }();
        return *t;
    }

    u64 AssetDatabase::idFromPath(std::string_view path)
    {
        const u64 h = gfx::hashString(path);
        return h ? h : 1;
    }

    AssetDatabase::AssetDatabase(gfx::GfxDevice& device, u32 maxVertices, u32 maxIndices)
        : m_device(device)
    {
        gfx::BufferDesc vb{};
        vb.size   = static_cast<u64>(maxVertices) * sizeof(Vertex);
        vb.stride = sizeof(Vertex);
        vb.usage  = gfx::BufferUsage::ShaderResource | gfx::BufferUsage::UnorderedAccess;
        vb.name   = "GeometryPool.Vertices";
        m_vertexBuffer = device.createBuffer(vb);

        gfx::BufferDesc ib{};
        ib.size  = static_cast<u64>(maxIndices) * sizeof(u32);
        ib.usage = gfx::BufferUsage::Index | gfx::BufferUsage::ShaderResource;
        ib.name  = "GeometryPool.Indices";
        m_indexBuffer = device.createBuffer(ib);

        m_vertexAlloc.reset(maxVertices);
        m_indexAlloc.reset(maxIndices);

        m_resolver.pathOf = [this](u64 id) { return pathOf(id); };
        m_resolver.idOf   = [this](const std::string& p, AssetKind k) { return resolve(p, k); };

        m_classLibrary = std::make_unique<entity::ClassLibrary>(*this);
        m_resolver.classes = m_classLibrary.get();

        m_io = std::make_unique<AsyncFileReader>();
        m_streamer = std::make_unique<TextureStreamer>(device, *m_io);
        m_clusterStreamer = std::make_unique<ClusterStreamer>(device, *m_io);
        (void)materialType();
        createBuiltins();
    }

    AssetDatabase::~AssetDatabase()
    {
        m_io.reset();  // the streamers only read from it in update()
        m_streamer.reset();
        m_clusterStreamer.reset();
        for (auto& [id, t] : m_textures)
        {
            if (t->texture.isValid()) m_device.destroy(t->texture);
        }
        for (auto& [key, a] : m_impostors)
            for (gfx::TextureHandle t : a->textures) m_device.destroy(t);
        m_device.destroy(m_vertexBuffer);
        m_device.destroy(m_indexBuffer);
        if (m_skinWeightBuffer.isValid()) m_device.destroy(m_skinWeightBuffer);
        for (auto& [id, m] : m_meshes) if (m->morphBuffer.isValid()) m_device.destroy(m->morphBuffer);
        for (gfx::BufferHandle h : { m_meshletBuffer, m_meshletVertexBuffer, m_meshletTriangleBuffer, m_dagGroupBuffer, m_dagMemberBuffer, m_dagClusterBuffer })
        {
            if (h.isValid()) m_device.destroy(h);
        }
    }

    // =================================================================================
    // Registration
    // =================================================================================
    void makeSkinnedLods(MeshData& data)
    {
        constexpr usize kFewest = 700;  // triangles: below this the silhouette of a limb goes
        if (data.skinWeights.size() != data.vertices.size() || data.vertices.empty() || !data.lods.empty() || data.indices.size() / 3 < 2 * kFewest) return;
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<Vec3> positions(data.vertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = data.vertices[i].position;
        // Half a million triangles take seconds, so the levels are kept: one count and error each, then their indices.
        constexpr u64 kVersion = 1;
        u64 source = hashBytes(positions.data(), positions.size() * sizeof(Vec3), kVersion);
        source = hashBytes(data.indices.data(), data.indices.size() * sizeof(u32), source);
        const std::filesystem::path cache = derivedDataDirectory() / "SkinnedLods" / std::format("{:016x}.achlod", source);
        if (std::ifstream in(cache, std::ios::binary); in)
        {
            struct Entry { u32 count; f32 error; };
            u32 levels = 0;
            in.read(reinterpret_cast<char*>(&levels), 4);
            bool good = in.good() && levels > 0 && levels < kMaxMeshLods;
            for (u32 l = 0; good && l < levels; ++l)
            {
                Entry e{};
                in.read(reinterpret_cast<char*>(&e), sizeof(e));
                good = in.good() && e.count >= 3 && e.count % 3 == 0 && e.count <= data.indices.size();
                if (!good) break;
                MeshData::Lod level{ std::vector<u32>(e.count), e.error };
                in.read(reinterpret_cast<char*>(level.indices.data()), static_cast<std::streamsize>(e.count) * 4);
                good = in.good() && std::all_of(level.indices.begin(), level.indices.end(), [&](u32 i) { return i < positions.size(); });
                data.lods.push_back(std::move(level));
            }
            if (!good) data.lods.clear();
        }
        const bool cached = !data.lods.empty();
        const std::vector<u32>* finer = &data.indices;
        data.lods.reserve(kMaxMeshLods);
        for (f32 error = 0.0f; !cached && data.lods.size() + 1 < kMaxMeshLods && finer->size() / 3 >= 2 * kFewest;)
        {
            SimplifyResult r = simplifyMesh(positions, *finer, finer->size() / 2, 0.0f);
            if (r.indices.empty() || r.indices.size() > finer->size() * 85 / 100) break;
            error = (std::max)(error, r.error);
            data.lods.push_back({ std::move(r.indices), error });
            finer = &data.lods.back().indices;
        }
        if (data.lods.empty()) return;
        if (!cached && data.indices.size() / 3 > 20000)
        {
            std::vector<u8> bytes;
            const auto put = [&](const void* p, usize n) { bytes.insert(bytes.end(), static_cast<const u8*>(p), static_cast<const u8*>(p) + n); };
            const u32 levels = static_cast<u32>(data.lods.size());
            put(&levels, 4);
            for (const MeshData::Lod& l : data.lods)
            {
                const u32 count = static_cast<u32>(l.indices.size());
                put(&count, 4);
                put(&l.error, 4);
                put(l.indices.data(), l.indices.size() * 4);
            }
            (void)writeFileAtomic(cache, bytes);  // without it they are made again next time
        }

        std::vector<u32> place(
data.vertices.size(), kInvalidIndex), order;
        order.reserve(place.size());
        const auto take = [&](u32 v) { if (place[v] == kInvalidIndex) { place[v] = static_cast<u32>(order.size()); order.push_back(v); } };
        for (usize l = data.lods.size(); l-- > 0;) for (const u32 v : data.lods[l].indices) take(v);
        for (const u32 v : data.indices) take(v);
        for (u32 v = 0; v < place.size(); ++v) take(v);

        std::vector<Vertex> vertices(order.size());
        std::vector<SkinWeight> weights(order.size());
        for (usize i = 0; i < order.size(); ++i) { vertices[i] = data.vertices[order[i]]; weights[i] = data.skinWeights[order[i]]; }
        data.vertices    = std::move(vertices);
        data.skinWeights = std::move(weights);
        for (u32& i : data.indices) i = place[i];
        for (MeshData::Lod& l : data.lods) for (u32& i : l.indices) i = place[i];
        for (MorphTarget& t : data.morphs) for (MorphTarget::Delta& d : t.deltas) if (d.vertex < place.size()) d.vertex = place[d.vertex];
        ACH_LOG_INFO("Assets", "Skinned LODs: {} levels down to {} triangles, error {:.4f}, {} in {:.0f} ms.", data.lods.size() + 1, data.lods.back().indices.size() / 3,
            data.lods.back().error, cached ? "read" : "made", std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }

    std::string checkSkinnedLods()
    {
        MeshData m = primitives::sphere();
        const MeshData old = m;
        m.skinWeights.resize(m.vertices.size());
        for (u32 i = 0; i < m.vertices.size(); ++i) m.skinWeights[i].joints[0] = i;  // to find it again
        m.morphs.push_back({ "Move", { { 7, { 1, 0, 0 }, {} } } });
        makeSkinnedLods(m);
        if (m.lods.empty() || m.vertices.size() != old.vertices.size() || m.indices.size() != old.indices.size()) return "no levels";
        for (usize i = 0; i < m.indices.size(); ++i)
            if (m.skinWeights[m.indices[i]].joints[0] != old.indices[i] || (m.vertices[m.indices[i]].position - old.vertices[old.indices[i]].position).lengthSq() > 0.0f) return "a triangle lost its vertices";
        if (m.skinWeights[m.morphs[0].deltas[0].vertex].joints[0] != 7) return "a morph target moves another vertex";
        usize before = m.vertices.size();
        for (const MeshData::Lod& l : m.lods)
        {
            const usize used = usize{ *std::max_element(l.indices.begin(), l.indices.end()) } + 1;
            std::vector<bool> seen(used, false);
            for (const u32 i : l.indices) seen[i] = true;
            if (used >= before || std::find(seen.begin(), seen.end(), false) != seen.end()) return "a level does not use the first vertices";
            before = used;
        }
        gfx::TlsfAllocator pool(1000);
        const auto a = pool.allocate(600), b = pool.allocate(300);
        if (!a.isValid() || !b.isValid() || pool.allocate(500).isValid()) return "the pool is not full";
        pool.grow(1500);
        const auto c = pool.allocate(560);  // the rest of the old end and the new room are one block
        if (!c.isValid() || c.offset < 900 || c.offset + 560 > 1500) return "the pool did not grow";
        for (const auto& x : { a, b, c }) pool.free(x);
        if (pool.freeUnits() != 1500 || !pool.isEmpty() || !pool.allocate(1400).isValid()) return "the grown pool is in pieces";
        return {};
    }

    u64 AssetDatabase::addMesh(const std::string& path, const std::string& name, MeshData data, bool buildLodChain)
    {
        const u64 id = idFromPath(path);
        if (m_meshes.contains(id)) return id;
        if (data.vertices.empty() || data.indices.empty()) return 0;
        if (buildLodChain && !data.skinWeights.empty()) { makeSkinnedLods(data); buildLodChain = false; }  // T13.7

        auto m = std::make_unique<MeshAsset>();
        m->id   = id;
        m->path = path;
        m->name = name;
        m->vertexAlloc = m_vertexAlloc.allocate(static_cast<u32>(data.vertices.size()));
        if (!m->vertexAlloc.isValid())
        {
            m_verticesWanted += data.vertices.size();
            growVertexPool();
            m->vertexAlloc = m_vertexAlloc.allocate(static_cast<u32>(data.vertices.size()));
        }
        m->indexAlloc  = allocateIndices(data.indices.size());
        if (!m->vertexAlloc.isValid() || !m->indexAlloc.isValid())
        {
            ACH_LOG_ERROR("Assets", "Geometry pool exhausted while adding '{}' ({} verts, {} indices).",
                path, data.vertices.size(), data.indices.size());
            if (m->vertexAlloc.isValid()) m_vertexAlloc.free(m->vertexAlloc);
            if (m->indexAlloc.isValid()) m_indexAlloc.free(m->indexAlloc);
            return 0;
        }
        m->firstVertex = m->vertexAlloc.offset;
        m->vertexCount = static_cast<u32>(data.vertices.size());
        m->firstIndex  = m->indexAlloc.offset;
        m->indexCount  = static_cast<u32>(data.indices.size());

        for (const Vertex& v : data.vertices) m->bounds.expand(v.position);
        const Vec3 c = m->bounds.center();
        f32 r = 0.0f;
        for (const Vertex& v : data.vertices) r = (std::max)(r, (v.position - c).lengthSq());
        m->sphere = Vec4(c, std::sqrt(r));

        if (!data.skinWeights.empty() && data.skinWeights.size() == data.vertices.size())
        {
            m->firstSkin = static_cast<u32>(m_skinWeights.size());
            m->skinned   = true;
            m_skinWeights.insert(m_skinWeights.end(), data.skinWeights.begin(), data.skinWeights.end());
            m->cpuSkinWeights  = data.skinWeights;
            m->jointBounds     = jointBounds(data.vertices, data.skinWeights);
            noteSkinDirty(m->firstSkin, static_cast<u32>(data.skinWeights.size()));
        }

        if (!data.morphs.empty())
        {
            m->morphs = std::move(data.morphs);
            uploadMorphs(*m);
        }

        m->rayOnly = data.rayOnly;
        m->windHierarchy = data.windHierarchy;
        if (!data.rayOnly) buildMeshlets(*m, data, data.indices, m->firstMeshlet, m->meshletCount);
        MeshLod base{};
        base.firstIndex   = m->firstIndex;
        base.indexCount   = m->indexCount;
        base.firstMeshlet = m->firstMeshlet;
        base.meshletCount = m->meshletCount;
        base.indexAlloc   = m->indexAlloc;
        base.vertexCount  = m->vertexCount;
        m->lods.push_back(base);
        m->maxMeshletCount = m->meshletCount;

        auto& up = m_device.uploads();
        up.uploadBuffer(m_vertexBuffer, static_cast<u64>(m->firstVertex) * sizeof(Vertex), data.vertices.data(), data.vertices.size() * sizeof(Vertex));
        up.uploadBuffer(m_indexBuffer, static_cast<u64>(m->firstIndex) * sizeof(u32), data.indices.data(), data.indices.size() * sizeof(u32));
        if (buildLodChain) buildLods(*m, data);
        for (const MeshData::Lod& level : data.lods)  // T11.5
            if (!addLod(*m, data, level.indices, level.error)) break;

        if (!data.rayOnly)
        {
            m->cpuVertices = std::move(data.vertices);
            m->cpuIndices  = std::move(data.indices);
            if (data.windHierarchy) m->cpuLods = std::move(data.lods);
        }

        m_meshOrder.push_back(id);
        MeshAsset& there = *m_meshes.emplace(id, std::move(m)).first->second;
        if (there.skinned)  // T23.3: nobody has seen it yet, so it is no new revision
            for (const auto& [skeleton, rig] : m_rigs)
                if (m_skeletons.contains(skeleton) && std::any_of(rig.weights.begin(), rig.weights.end(), [&](const RigWeights& w) { return w.mesh == path; })) { putRigWeights(rig, there, true); there.revision = 1; }
        return id;
    }

    // ---- T23.3: rigs ------------------------------------------------------------------------------------------------
    void AssetDatabase::noteSkinDirty(u32 first, u32 count)
    {
        m_skinDirtyFrom    = (std::min)(m_skinDirtyFrom, first);
        m_skinDirtyTo      = (std::max)(m_skinDirtyTo, first + count);
        m_skinWeightsDirty = true;
    }

    bool AssetDatabase::setSkinWeights(u64 id, std::span<const SkinWeight> weights, bool settled)
    {
        const auto it = m_meshes.find(id);
        if (it == m_meshes.end() || !it->second->skinned || weights.size() != it->second->cpuSkinWeights.size()) return false;
        MeshAsset& m = *it->second;
        m_madeWeights.try_emplace(id, m.cpuSkinWeights);
        if (weights.data() != m.cpuSkinWeights.data()) std::copy(weights.begin(), weights.end(), m.cpuSkinWeights.begin());
        std::copy(weights.begin(), weights.end(), m_skinWeights.begin() + m.firstSkin);
        noteSkinDirty(m.firstSkin, static_cast<u32>(weights.size()));
        if (!settled) return true;
        if (m.cpuVertices.size() == weights.size()) m.jointBounds = jointBounds(m.cpuVertices, m.cpuSkinWeights);
        ++m.revision;
        return true;
    }

    std::span<const SkinWeight> AssetDatabase::madeWeights(u64 id) const
    {
        if (const auto it = m_madeWeights.find(id); it != m_madeWeights.end()) return it->second;
        const MeshAsset* m = mesh(id);
        return m ? std::span<const SkinWeight>(m->cpuSkinWeights) : std::span<const SkinWeight>();
    }

    void AssetDatabase::putRigWeights(const RigAsset& rig, MeshAsset& mesh, bool settled)
    {
        const SkeletonAsset* skeleton = this->skeleton(idFromPath(rig.skeleton));
        if (!skeleton) return;
        for (const RigWeights& w : rig.weights)
        {
            if (w.mesh != mesh.path) continue;
            const std::span<const SkinWeight> made = madeWeights(mesh.id);
            std::vector<SkinWeight> now(made.begin(), made.end());
            const u32 met = applyWeights(w, *skeleton, mesh.cpuVertices, now);
            if (met < w.points.size()) ACH_LOG_WARN("Rig", "'{}': {} of {} corrected places are not in the model any more", mesh.path, w.points.size() - met, w.points.size());
            (void)setSkinWeights(mesh.id, now, settled);
        }
    }

    u64 AssetDatabase::setRig(RigAsset rig)
    {
        const u64 id = idFromPath(rig.skeleton);
        if (rig.skeleton.empty()) return 0;
        const auto old = m_rigs.find(id);
        if (old != m_rigs.end())  // meshes that are not in the new one get their own weights back
            for (const RigWeights& w : old->second.weights)
            {
                const u64 mesh = idFromPath(w.mesh);
                const auto made = m_madeWeights.find(mesh);
                if (made == m_madeWeights.end() || std::any_of(rig.weights.begin(), rig.weights.end(), [&](const RigWeights& x) { return x.mesh == w.mesh; })) continue;
                const std::vector<SkinWeight> back = made->second;
                (void)setSkinWeights(mesh, back);
            }
        if (rig.path.empty() && old != m_rigs.end()) rig.path = old->second.path;
        const RigAsset& r = m_rigs.insert_or_assign(id, std::move(rig)).first->second;
        rigChanged(id);
        for (const RigWeights& w : r.weights) if (const auto m = m_meshes.find(idFromPath(w.mesh)); m != m_meshes.end()) putRigWeights(r, *m->second, true);
        return id;
    }

    RigAsset* AssetDatabase::editRig(u64 skeletonId)
    {
        if (const auto it = m_rigs.find(skeletonId); it != m_rigs.end()) return &it->second;
        const SkeletonAsset* s = skeleton(skeletonId);
        if (!s) return nullptr;
        RigAsset r;
        r.name     = s->name;
        r.skeleton = s->path;
        std::string file;
        for (const char c : s->name) file += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ' ? c : '_';
        if (file.empty()) file = "Rig";
        const auto taken = [&](const std::string& p) { std::error_code ec; return std::any_of(m_rigs.begin(), m_rigs.end(), [&](const auto& x) { return x.second.path == p; }) || std::filesystem::exists(m_contentRoot + p, ec); };
        r.path = std::string(kRigFolder) + file + ".achrig";
        for (u32 n = 2; taken(r.path); ++n) r.path = std::format("{}{} {}.achrig", kRigFolder, file, n);
        RigAsset& out = m_rigs.emplace(skeletonId, std::move(r)).first->second;
        out.revision  = ++m_rigRevision;
        return &out;
    }

    const RigAsset* AssetDatabase::rig(u64 skeleton) const
    {
        const auto it = m_rigs.find(skeleton);
        return it != m_rigs.end() ? &it->second : nullptr;
    }

    u64 AssetDatabase::setGarment(GarmentRecipe recipe)
    {
        if (recipe.path.empty())
        {
            std::string file;
            for (const char c : recipe.name) file += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ') ? c : '_';
            if (file.empty()) file = "Garment";
            recipe.path = std::string(kGarmentFolder) + file + ".achgarment";
        }
        const u64 id = idFromPath(recipe.path);
        recipe.revision = ++m_garmentRevision;
        auto& slot = m_garments[id];
        if (!slot) m_garmentOrder.push_back(id);
        slot = std::make_unique<GarmentRecipe>(std::move(recipe));
        return id;
    }

    const GarmentRecipe* AssetDatabase::garment(u64 id) const
    {
        const auto it = m_garments.find(id);
        return it != m_garments.end() ? it->second.get() : nullptr;
    }

    GarmentRecipe* AssetDatabase::editGarment(u64 id)
    {
        const auto it = m_garments.find(id);
        if (it == m_garments.end()) return nullptr;
        it->second->revision = ++m_garmentRevision;
        return it->second.get();
    }

    void AssetDatabase::rigChanged(u64 skeleton)
    {
        const auto it = m_rigs.find(skeleton);
        if (it == m_rigs.end()) return;
        it->second.revision = ++m_rigRevision;
        std::vector<anim::BoneMask> masks;  // T22.1: layers can name a group
        for (const RigGroup& g : it->second.groups)
        {
            anim::BoneMask m;
            m.name = g.name;
            for (const std::string& b : g.bones) m.boneWeights.emplace_back(b, 1.0f);
            masks.push_back(std::move(m));
        }
        anim::setSkeletonMasks(skeleton, std::move(masks));
    }

    // First where each vertex's entries begin (one more than there are vertices), then the entries, 16 bytes each:
    // position and normal as six half floats, and the target.
    void AssetDatabase::uploadMorphs(MeshAsset& m)
    {
        std::vector<u32> count(m.vertexCount + 1, 0u);
        std::vector<f32> reach(m.vertexCount, 0.0f);
        for (MorphTarget& t : m.morphs)
        {
            std::erase_if(t.deltas, [&](const MorphTarget::Delta& d) { return d.vertex >= m.vertexCount; });
            for (const MorphTarget::Delta& d : t.deltas) { ++count[d.vertex]; reach[d.vertex] += d.position.length(); }
        }
        m.morphReach = reach.empty() ? 0.0f : *std::max_element(reach.begin(), reach.end());
        std::vector<u32> data(m.vertexCount + 1);
        u32 at = m.vertexCount + 1;
        for (u32 v = 0; v <= m.vertexCount; ++v) { data[v] = at; at += count[v] * 4; }
        data.resize(at);
        std::vector<u32> next(data.begin(), data.begin() + m.vertexCount);
        for (u32 t = 0; t < m.morphs.size(); ++t)
            for (const MorphTarget::Delta& d : m.morphs[t].deltas)
            {
                const auto half = [](f32 a, f32 b) { return u32{ DirectX::PackedVector::XMConvertFloatToHalf(a) } | (u32{ DirectX::PackedVector::XMConvertFloatToHalf(b) } << 16); };
                u32* e = &data[next[d.vertex]];
                e[0] = half(d.position.x, d.position.y);
                e[1] = half(d.position.z, d.normal.x);
                e[2] = half(d.normal.y, d.normal.z);
                e[3] = t;
                next[d.vertex] += 4;
            }
        gfx::BufferDesc b{};
        b.size   = data.size() * 4;
        b.stride = 4;
        b.usage  = gfx::BufferUsage::ShaderResource;
        b.name   = "Morphs";
        if (m.morphBuffer.isValid()) m_device.destroy(m.morphBuffer);
        m.morphBuffer = m_device.createBuffer(b, data.data());
    }

    bool AssetDatabase::updateMesh(u64 id, MeshData data, bool buildLodChain)
    {
        auto it = m_meshes.find(id);
        if (it == m_meshes.end() || data.vertices.empty() || data.indices.empty()) return false;
        MeshAsset& m = *it->second;

        const bool sameVerts   = data.vertices.size() == m.vertexCount;
        const bool sameIndices = data.indices.size() == m.indexCount;
        if (!sameVerts)
        {
            if (m.vertexAlloc.isValid()) m_vertexAlloc.free(m.vertexAlloc);
            m.vertexAlloc = m_vertexAlloc.allocate(static_cast<u32>(data.vertices.size()));
            if (!m.vertexAlloc.isValid()) return false;
            m.firstVertex = m.vertexAlloc.offset;
            m.vertexCount = static_cast<u32>(data.vertices.size());
        }
        if (!sameIndices || m.lods.size() > 1)
        {
            for (usize l = 1; l < m.lods.size(); ++l)
            {
                if (m.lods[l].indexAlloc.isValid()) m_indexAlloc.free(m.lods[l].indexAlloc);
            }
            if (!sameIndices)
            {
                if (m.indexAlloc.isValid()) m_indexAlloc.free(m.indexAlloc);
                m.indexAlloc = allocateIndices(data.indices.size());
                if (!m.indexAlloc.isValid()) return false;
                m.firstIndex = m.indexAlloc.offset;
                m.indexCount = static_cast<u32>(data.indices.size());
            }
        }

        m.bounds = AABB{};
        for (const Vertex& v : data.vertices) m.bounds.expand(v.position);
        const Vec3 c = m.bounds.center();
        f32 r = 0.0f;
        for (const Vertex& v : data.vertices) r = (std::max)(r, (v.position - c).lengthSq());
        m.sphere = Vec4(c, std::sqrt(r));

        auto& up = m_device.uploads();
        up.uploadBuffer(m_vertexBuffer, static_cast<u64>(m.firstVertex) * sizeof(Vertex), data.vertices.data(), data.vertices.size() * sizeof(Vertex));
        up.uploadBuffer(m_indexBuffer, static_cast<u64>(m.firstIndex) * sizeof(u32), data.indices.data(), data.indices.size() * sizeof(u32));

        if (data.rayOnly)
        {
            ++m.revision;
            return true;
        }

        // Update existing meshlet bounds/cones in-place when topology is unchanged (fast path for terrain sculpting).
        if (sameVerts && sameIndices && !buildLodChain && m.lods.size() == 1 && m.meshletCount > 0)
        {
            for (u32 mi = 0; mi < m.meshletCount; ++mi)
            {
                Meshlet& ml = m_meshlets[m.firstMeshlet + mi];
                AABB box{};
                for (u32 vi = 0; vi < ml.vertexCount; ++vi)
                {
                    const u32 localIdx = m_meshletVertices[ml.vertexOffset + vi] - m.firstVertex;
                    box.expand(data.vertices[localIdx].position);
                }
                const Vec3 mc = box.center();
                f32 r2 = 0.0f;
                for (u32 vi = 0; vi < ml.vertexCount; ++vi)
                {
                    const u32 localIdx = m_meshletVertices[ml.vertexOffset + vi] - m.firstVertex;
                    r2 = (std::max)(r2, (data.vertices[localIdx].position - mc).lengthSq());
                }
                ml.sphere = Vec4(mc, std::sqrt(r2));
                ml.cone   = Vec4(0.0f, 1.0f, 0.0f, 2.0f);  // disable cone cull on sculpted meshlets
            }
            m_meshletsDirty = true;
        }
        else
        {
            m.lods.clear();
            const u32 v0 = static_cast<u32>(m_meshletVertices.size()), t0 = static_cast<u32>(m_meshletTriangles.size());
            buildMeshlets(m, data, data.indices, m.firstMeshlet, m.meshletCount);
            // T25.3: a mesh that is edited goes back into the room it had, or gets a bigger one with some to spare.
            const u32 nv = static_cast<u32>(m_meshletVertices.size()) - v0, nt = static_cast<u32>(m_meshletTriangles.size()) - t0;
            MeshAsset::Room& room = m.room;
            if (m.meshletCount <= room.meshlets && nv <= room.vertices && nt <= room.triangles)
            {
                for (u32 i = 0; i < m.meshletCount; ++i)
                {
                    Meshlet& ml = m_meshlets[room.meshlet + i] = m_meshlets[m.firstMeshlet + i];
                    ml.vertexOffset   = ml.vertexOffset - v0 + room.vertex;
                    ml.triangleOffset = ml.triangleOffset - t0 + room.triangle;
                }
                std::copy_n(m_meshletVertices.begin() + v0, nv, m_meshletVertices.begin() + room.vertex);
                std::copy_n(m_meshletTriangles.begin() + t0, nt, m_meshletTriangles.begin() + room.triangle);
                m_meshlets.resize(m.firstMeshlet);
                m_meshletVertices.resize(v0);
                m_meshletTriangles.resize(t0);
                m.firstMeshlet = room.meshlet;
            }
            else
            {
                room = { m.firstMeshlet, m.meshletCount + m.meshletCount / 2 + 2, v0, nv + nv / 2 + 64, t0, nt + nt / 2 + 64 };
                m_meshlets.resize(room.meshlet + room.meshlets);
                m_meshletVertices.resize(room.vertex + room.vertices);
                m_meshletTriangles.resize(room.triangle + room.triangles);
            }
            MeshLod base{};
            base.firstIndex   = m.firstIndex;
            base.indexCount   = m.indexCount;
            base.firstMeshlet = m.firstMeshlet;
            base.meshletCount = m.meshletCount;
            base.indexAlloc   = m.indexAlloc;
            m.lods.push_back(base);
            m.maxMeshletCount = m.meshletCount;
            if (buildLodChain) buildLods(m, data);
        }

        m.cpuVertices = std::move(data.vertices);
        m.cpuIndices  = std::move(data.indices);
        ++m.revision;
        return true;
    }

    gfx::TlsfAllocator::Allocation AssetDatabase::allocateDynamicVertices(u32 count)
    {
        auto a = m_vertexAlloc.allocate(count);
        if (!a.isValid()) m_verticesWanted += count;  // there from the next frame on
        return a;
    }

    void AssetDatabase::growVertexPool()
    {
        constexpr u64 kMost = 8'000'000;  // 366 MiB
        const u64 now = m_vertexAlloc.capacity(), want = (std::min)(kMost, (std::max)(now + now / 2, now + m_verticesWanted + m_verticesWanted / 4));
        m_verticesWanted = 0;
        if (want <= now)
        {
            if (!m_vertexPoolFull) ACH_LOG_WARN("Assets", "The vertex pool is full ({} million): some animated meshes keep their rest pose.", now / 1'000'000);
            m_vertexPoolFull = true;
            return;
        }
        gfx::BufferDesc d = m_device.get(m_vertexBuffer).desc;
        d.size = want * sizeof(Vertex);
        const gfx::BufferHandle bigger = m_device.createBuffer(d);
        // Everything written so far, then the copy, then whatever comes next.
        m_device.uploads().waitIdle();
        m_device.uploads().copyBuffer(m_device.get(bigger), 0, m_device.get(m_vertexBuffer), 0, now * sizeof(Vertex));
        m_device.uploads().waitIdle();  // also for the copy queue: it writes to the new buffer next
        m_device.destroy(m_vertexBuffer);
        m_vertexBuffer = bigger;
        m_vertexAlloc.grow(static_cast<u32>(want));
        ACH_LOG_INFO("Assets", "Vertex pool grown from {:.1f} to {:.1f} million.", static_cast<f64>(now) * 1e-6, static_cast<f64>(want) * 1e-6);
    }

    gfx::TlsfAllocator::Allocation AssetDatabase::allocateIndices(usize count)
    {
        gfx::TlsfAllocator::Allocation a = m_indexAlloc.allocate(static_cast<u32>(count));
        constexpr u64 kMost = 96'000'000;  // 366 MiB
        const u64 now = m_indexAlloc.capacity(), want = (std::min)(kMost, (std::max)(now + now / 2, now + count + count / 4));
        if (a.isValid() || want < now + count) return a;
        gfx::BufferDesc d = m_device.get(m_indexBuffer).desc;
        d.size = want * sizeof(u32);
        const gfx::BufferHandle bigger = m_device.createBuffer(d);
        m_device.uploads().waitIdle();  // as in growVertexPool
        m_device.uploads().copyBuffer(m_device.get(bigger), 0, m_device.get(m_indexBuffer), 0, now * sizeof(u32));
        m_device.uploads().waitIdle();
        m_device.destroy(m_indexBuffer);
        m_indexBuffer = bigger;
        m_indexAlloc.grow(static_cast<u32>(want));
        ACH_LOG_INFO("Assets", "Index pool grown from {:.1f} to {:.1f} million.", static_cast<f64>(now) * 1e-6, static_cast<f64>(want) * 1e-6);
        return m_indexAlloc.allocate(static_cast<u32>(count));
    }

    void AssetDatabase::freeDynamicVertices(gfx::TlsfAllocator::Allocation alloc)
    {
        if (alloc.isValid()) m_vertexAlloc.free(alloc);
    }

    u64 AssetDatabase::addTexture(const std::string& path, const std::string& name, const u8* rgba, u32 width, u32 height, bool srgb)
    {
        return addTexture(path, name, rgba, width, height, srgb ? TextureKind::Color : TextureKind::Linear,
            hashBytes(rgba, static_cast<usize>(width) * height * 4, (static_cast<u64>(width) << 32) | height));
    }

    u64 AssetDatabase::addTexture(const std::string& path, const std::string& name, const u8* rgba, u32 width, u32 height,
                                  TextureKind kind, u64 sourceHash)
    {
        return addTextureSource(path, name, kind, sourceHash, [&](std::vector<u8>& out, u32& w, u32& h) {
            out.assign(rgba, rgba + static_cast<usize>(width) * height * 4);
            w = width;
            h = height;
            return true;
        });
    }

    u64 AssetDatabase::addTextureSource(const std::string& path, const std::string& name, TextureKind kind, u64 sourceHash,
                                        const TextureProducer& produce)
    {
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;

        const std::filesystem::path cooked = cookedTexturePath(id, sourceHash, kind);
        std::error_code ec;
        CookedTextureHeader old{};
        // T10.7: files of very large textures cooked before tiles existed are cooked again.
        if (!std::filesystem::exists(cooked, ec) || (readCookedHeader(cooked, old) && wantsTiledLayout(old.width, old.height) && !old.mips[0].tiled))
        {
            std::vector<u8> rgba;
            u32 w = 0, h = 0;
            if (!produce(rgba, w, h) || w == 0 || h == 0 || rgba.size() < static_cast<usize>(w) * h * 4)
            {
                ACH_LOG_WARN("Assets", "Could not produce texture '{}'.", path);
                return 0;
            }
            const auto t0 = std::chrono::steady_clock::now();
            std::string error;
            if (!cookTexture(rgba.data(), w, h, kind, cooked, m_device.jobSystem(), &error))
            {
                ACH_LOG_WARN("Assets", "Cooking '{}' failed ({}); using an uncompressed, fully resident texture.", name, error);
                return addTextureUncooked(path, name, rgba.data(), w, h, kind == TextureKind::Color);
            }
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ACH_LOG_INFO("Assets", "Cooked texture '{}' ({}x{}) in {:.0f} ms.", name, w, h, ms);
        }

        if (const u64 added = registerStreamed(id, path, name, kind, cooked))
        {
            m_textures.at(added)->contentHash = sourceHash;
            return added;
        }
        {
            std::vector<u8> rgba;
            u32 w = 0, h = 0;
            if (!produce(rgba, w, h) || w == 0 || h == 0) return 0;
            return addTextureUncooked(path, name, rgba.data(), w, h, kind == TextureKind::Color);
        }
    }

    u64 AssetDatabase::addTextureRows(const std::string& path, const std::string& name, TextureKind kind, u64 sourceHash, u32 width, u32 height,
                                      const TextureRowSource& rows, bool cook)
    {
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;
        const std::filesystem::path cooked = cookedTexturePath(id, sourceHash, kind);
        std::error_code ec;
        if (!std::filesystem::exists(cooked, ec))
        {
            if (!cook) return 0;
            const auto t0 = std::chrono::steady_clock::now();
            std::string error;
            if (!cookTextureTiled(width, height, kind, false, rows, cooked, m_device.jobSystem(), &error))
            {
                ACH_LOG_WARN("Assets", "Cooking '{}' failed ({}).", name, error);
                return 0;
            }
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ACH_LOG_INFO("Assets", "Cooked texture '{}' ({}x{}, {} MiB) in {:.1f} s.", name, width, height, std::filesystem::file_size(cooked, ec) >> 20, ms / 1000.0);
        }
        return registerStreamed(id, path, name, kind, cooked);
    }

    std::string AssetDatabase::describeStreaming() const
    {
        const auto io = m_io->stats();
        const LatencyHistogram& tiles = m_streamer->stats().tileLatency;
        const LatencyHistogram& pages = m_clusterStreamer->stats().latency;
        if (io.reads == 0) return {};
        std::string s = std::format("File reads: {}, {} reads ({} by DirectStorage), {:.1f} MiB from {:.1f} MiB on disk, up to {} at a time, {:.1f} ms on average, 95% within {:.0f} ms, worst {:.0f} ms",
            m_io->direct() ? "DirectStorage" : "one thread", io.reads, io.directReads, io.bytes / 1048576.0, io.diskBytes / 1048576.0, io.peakInFlight, io.latency.mean(),
            io.latency.percentile(0.95f), io.latency.worst);
        const auto add = [&](const LatencyHistogram& l, const char* what) {
            if (l.total > 0) s += std::format(" | {} {}, wanted until usable: {:.0f} ms on average, 95% within {:.0f} ms, worst {:.0f} ms", l.total, what, l.mean(), l.percentile(0.95f), l.worst);
        };
        add(tiles, "texture tiles");
        add(pages, "cluster pages on screen");
        return s;
    }

    u64 AssetDatabase::addPakTexture(const std::string& path, const std::string& name, TextureKind kind,
                                      const std::filesystem::path& file, u64 offset, u64 size)
    {
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;
        return registerStreamed(id, path, name, kind, file, offset, size);
    }

    u64 AssetDatabase::registerStreamed(u64 id, const std::string& path, const std::string& name, TextureKind kind, const std::filesystem::path& cooked, u64 offset, u64 size)
    {
        const u32 slot = m_streamer->add(cooked, name, offset, size);
        if (slot == kInvalidIndex) return 0;
        auto t = std::make_unique<TextureAsset>();
        t->id         = id;
        t->path       = path;
        t->name       = name;
        t->srv        = m_streamer->srv(slot);
        t->streamSlot = slot;
        t->width      = m_streamer->width(slot);
        t->height     = m_streamer->height(slot);
        t->srgb       = kind == TextureKind::Color;
        t->kind       = kind;
        m_textureOrder.push_back(id);
        m_textures.emplace(id, std::move(t));
        return id;
    }

    u64 AssetDatabase::addTextureUncooked(const std::string& path, const std::string& name, const u8* rgba, u32 width, u32 height, bool srgb)
    {
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;

        const u16 mips = gfx::TextureDesc::fullMipCount(width, height);
        gfx::TextureDesc td{};
        td.width     = width;
        td.height    = height;
        td.mipLevels = mips;
        td.format    = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        td.usage     = gfx::TextureUsage::ShaderResource;
        td.name      = name;
        auto t = std::make_unique<TextureAsset>();
        t->id      = id;
        t->path    = path;
        t->name    = name;
        t->width   = width;
        t->height  = height;
        t->srgb    = srgb;
        t->texture = m_device.createTexture(td);
        t->srv     = m_device.get(t->texture).srv;

        // Box-filtered mip chain (gamma-correct for sRGB data).
        std::vector<std::vector<u8>> levels;
        levels.emplace_back(rgba, rgba + static_cast<usize>(width) * height * 4);
        u32 w = width, h = height;
        for (u16 m = 1; m < mips; ++m)
        {
            const u32 nw = (std::max)(1u, w / 2), nh = (std::max)(1u, h / 2);
            const std::vector<u8>& src = levels.back();
            std::vector<u8> dst(static_cast<usize>(nw) * nh * 4);
            for (u32 y = 0; y < nh; ++y)
            {
                for (u32 x = 0; x < nw; ++x)
                {
                    for (u32 c = 0; c < 4; ++c)
                    {
                        f32 sum = 0.0f;
                        for (u32 dy = 0; dy < 2; ++dy)
                        {
                            for (u32 dx = 0; dx < 2; ++dx)
                            {
                                const u32 sx = (std::min)(x * 2 + dx, w - 1), sy = (std::min)(y * 2 + dy, h - 1);
                                const f32 v = src[(static_cast<usize>(sy) * w + sx) * 4 + c] / 255.0f;
                                sum += (srgb && c < 3) ? srgbToLinear(v) : v;
                            }
                        }
                        f32 avg = sum * 0.25f;
                        if (srgb && c < 3) avg = linearToSrgb(avg);
                        dst[(static_cast<usize>(y) * nw + x) * 4 + c] = static_cast<u8>(std::clamp(avg, 0.0f, 1.0f) * 255.0f + 0.5f);
                    }
                }
            }
            levels.push_back(std::move(dst));
            w = nw;
            h = nh;
        }

        std::vector<gfx::SubresourceData> subs(mips);
        w = width;
        h = height;
        for (u16 m = 0; m < mips; ++m)
        {
            subs[m].data       = levels[m].data();
            subs[m].rowPitch   = static_cast<u64>(w) * 4;
            subs[m].slicePitch = static_cast<u64>(w) * h * 4;
            w = (std::max)(1u, w / 2);
            h = (std::max)(1u, h / 2);
        }
        m_device.uploads().uploadTexture(t->texture, subs);

        m_textureOrder.push_back(id);
        m_textures.emplace(id, std::move(t));
        return id;
    }

    u64 AssetDatabase::loadTextureFile(const std::string& file, bool srgb)
    {
        return loadTextureFile(file, srgb ? TextureKind::Color : TextureKind::Linear);
    }

    u64 AssetDatabase::reloadTextureFile(const std::string& file, bool srgb)
    {
        const u64 id = idFromPath(file + (srgb ? "" : "#linear"));
        if (const auto it = m_textures.find(id); it != m_textures.end())
        {
            if (it->second->streamSlot == kInvalidIndex) m_device.destroy(it->second->texture);  // a streamed one keeps its slot until the project is closed
            m_textures.erase(it);
            std::erase(m_textureOrder, id);
        }
        return loadTextureFile(file, srgb);
    }

    u64 AssetDatabase::loadTextureFile(const std::string& file, TextureKind kind)
    {
        const std::string path = file + (kind == TextureKind::Color ? "" : "#linear");
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;
        // Source identity without decoding: path + size + modification time.
        std::error_code ec;
        const std::string disk = std::filesystem::exists(file, ec) ? file : m_contentRoot + file;  // scenes name it from the content root
        const u64 size  = std::filesystem::file_size(disk, ec);
        const auto time = std::filesystem::last_write_time(disk, ec).time_since_epoch().count();
        u64 hash = hashBytes(file.data(), file.size(), size);
        hash = hashBytes(&time, sizeof(time), hash);
        return addTextureSource(path, std::filesystem::path(file).filename().string(), kind, hash,
            [&](std::vector<u8>& rgba, u32& w, u32& h) {
                if (decodeImageFile(disk, rgba, w, h)) return true;
                ACH_LOG_WARN("Assets", "Could not decode image '{}'.", file);
                return false;
            });
    }

    u64 AssetDatabase::loadTextureMemory(const std::string& path, const std::string& name, const u8* bytes, usize size, bool srgb)
    {
        return loadTextureMemory(path, name, bytes, size, srgb ? TextureKind::Color : TextureKind::Linear);
    }

    u64 AssetDatabase::loadTextureMemory(const std::string& path, const std::string& name, const u8* bytes, usize size, TextureKind kind)
    {
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;
        return addTextureSource(path, name, kind, hashBytes(bytes, size), [&](std::vector<u8>& rgba, u32& w, u32& h) {
            if (decodeImageMemory(bytes, size, rgba, w, h)) return true;
            ACH_LOG_WARN("Assets", "Could not decode embedded image '{}'.", path);
            return false;
        });
    }

    u64 AssetDatabase::addMaterial(const std::string& path, MaterialAsset material)
    {
        const u64 id = idFromPath(path);
        if (m_materials.contains(id)) return id;
        material.id   = id;
        material.path = path;
        m_materialOrder.push_back(id);
        m_materials.emplace(id, std::make_unique<MaterialAsset>(std::move(material)));
        return id;
    }

    u64 AssetDatabase::addOwnMaterial(const std::string& path, MaterialAsset material)
    {
        const u64 id = idFromPath(path);
        if (m_materials.contains(id)) return id;
        material.id   = id;
        material.path = path;
        m_ownMaterials.push_back(id);
        m_materials.emplace(id, std::make_unique<MaterialAsset>(std::move(material)));
        return id;
    }

    u64 AssetDatabase::liveTexture(const std::string& path)
    {
        const u64 id = idFromPath(path);
        if (m_textures.contains(id)) return id;
        if (m_liveNothing == kInvalidIndex)
        {
            static constexpr u8 kBlack[4] = { 0, 0, 0, 255 };
            m_liveNothing = m_textures.at(addTextureUncooked("builtin://live_nothing", "Nothing", kBlack, 1, 1, true))->srv;
            std::erase(m_textureOrder, idFromPath("builtin://live_nothing"));
        }
        auto t = std::make_unique<TextureAsset>();
        t->id   = id;
        t->path = path;
        t->name = path.starts_with("live://") ? path.substr(7) : path;
        t->live = true;
        t->srv  = m_liveNothing;
        m_textures.emplace(id, std::move(t));
        return id;
    }

    void AssetDatabase::showLive(u64 id, u32 srv, u32 width, u32 height)
    {
        const auto it = m_textures.find(id);
        if (it == m_textures.end() || !it->second->live) return;
        const bool on = srv != kInvalidIndex;
        it->second->srv    = on ? srv : m_liveNothing;
        it->second->width  = on ? width : 0;
        it->second->height = on ? height : 0;
    }

    u64 AssetDatabase::createMaterial(const std::string& name)
    {
        std::string unique = name;
        for (u32 n = 2; m_materials.contains(idFromPath("project://materials/" + unique)); ++n) unique = std::format("{} {}", name, n);
        MaterialAsset m{};
        m.name = unique;
        return addMaterial("project://materials/" + unique, std::move(m));
    }

    u64 AssetDatabase::addSkeleton(const std::string& path, SkeletonAsset skeleton)
    {
        const u64 id = idFromPath(path);
        if (m_skeletons.contains(id)) return id;
        skeleton.id   = id;
        skeleton.path = path;
        if (skeleton.name.empty()) skeleton.name = std::filesystem::path(path).stem().string();
        m_skeletonOrder.push_back(id);
        m_skeletons.emplace(id, std::make_unique<SkeletonAsset>(std::move(skeleton)));
        if (const auto r = m_rigs.find(id); r != m_rigs.end())  // T23.3: its meshes may have come first
            for (const RigWeights& w : r->second.weights) if (const auto m = m_meshes.find(idFromPath(w.mesh)); m != m_meshes.end()) putRigWeights(r->second, *m->second, true);
        return id;
    }

    u64 AssetDatabase::addAnimClip(const std::string& path, AnimClipAsset clip)
    {
        const u64 id = idFromPath(path);
        if (m_animClips.contains(id)) return id;
        clip.id   = id;
        clip.path = path;
        if (clip.name.empty()) clip.name = std::filesystem::path(path).stem().string();
        anim::noteProperties(clip);  // T22.2
        m_animClipOrder.push_back(id);
        m_animClips.emplace(id, std::make_unique<AnimClipAsset>(std::move(clip)));
        return id;
    }

    u64 AssetDatabase::addAnimGraph(const std::string& path, AnimGraphAsset graph)
    {
        const u64 id = idFromPath(path);
        if (auto it = m_animGraphs.find(id); it != m_animGraphs.end())
        {
            AnimGraphAsset& dst = *it->second;
            if (!graph.name.empty()) dst.name = std::move(graph.name);
            if (!graph.filePath.empty()) dst.filePath = std::move(graph.filePath);
            dst.json = std::move(graph.json);
            if (graph.hasFileTime) { dst.lastWrite = graph.lastWrite; dst.hasFileTime = true; }
            if (graph.compiled) dst.compiled = std::move(graph.compiled);
            dst.compileError = std::move(graph.compileError);
            ++dst.revision;
            return id;
        }
        graph.id   = id;
        graph.path = path;
        if (graph.name.empty()) graph.name = std::filesystem::path(path).stem().string();
        m_animGraphOrder.push_back(id);
        m_animGraphs.emplace(id, std::make_unique<AnimGraphAsset>(std::move(graph)));
        return id;
    }

    u64 AssetDatabase::addEffect(const std::string& path, EffectAsset effect)
    {
        const u64 id = idFromPath(path);
        if (m_effects.contains(id)) return id;
        effect.id   = id;
        effect.path = path;
        effect.name = std::filesystem::path(path).stem().string();
        m_effectOrder.push_back(id);
        m_effects.emplace(id, std::make_unique<EffectAsset>(std::move(effect)));
        return id;
    }

    EffectAsset* AssetDatabase::effect(u64 id)
    {
        const auto it = m_effects.find(id);
        return it != m_effects.end() ? it->second.get() : nullptr;
    }

    const EffectAsset* AssetDatabase::effect(u64 id) const { return const_cast<AssetDatabase*>(this)->effect(id); }

    u64 AssetDatabase::addSound(const std::string& path, SoundAsset sound)
    {
        const u64 id = idFromPath(path);
        if (m_sounds.contains(id)) return id;
        sound.id   = id;
        sound.path = path;
        sound.name = std::filesystem::path(path).stem().string();
        m_soundOrder.push_back(id);
        m_sounds.emplace(id, std::make_unique<SoundAsset>(std::move(sound)));
        return id;
    }

    SoundAsset* AssetDatabase::sound(u64 id)
    {
        const auto it = m_sounds.find(id);
        return it != m_sounds.end() ? it->second.get() : nullptr;
    }

    const SoundAsset* AssetDatabase::sound(u64 id) const { return const_cast<AssetDatabase*>(this)->sound(id); }

    u64 AssetDatabase::addSprite(const std::string& path, SpriteAsset sprite)
    {
        const u64 id = idFromPath(path);
        if (m_sprites.contains(id)) return id;
        sprite.id   = id;
        sprite.path = path;
        sprite.name = std::filesystem::path(path).stem().string();
        m_spriteOrder.push_back(id);
        m_sprites.emplace(id, std::make_unique<SpriteAsset>(std::move(sprite)));
        return id;
    }

    SpriteAsset* AssetDatabase::sprite(u64 id)
    {
        const auto it = m_sprites.find(id);
        return it != m_sprites.end() ? it->second.get() : nullptr;
    }

    const SpriteAsset* AssetDatabase::sprite(u64 id) const { return const_cast<AssetDatabase*>(this)->sprite(id); }

    u64 AssetDatabase::addWeather(const std::string& path, WeatherAsset weather)
    {
        const u64 id = idFromPath(path);
        if (m_weathers.contains(id)) return id;
        weather.id   = id;
        weather.path = path;
        weather.name = std::filesystem::path(path).stem().string();
        m_weatherOrder.push_back(id);
        m_weathers.emplace(id, std::make_unique<WeatherAsset>(std::move(weather)));
        return id;
    }

    WeatherAsset* AssetDatabase::weather(u64 id)
    {
        const auto it = m_weathers.find(id);
        return it != m_weathers.end() ? it->second.get() : nullptr;
    }

    const WeatherAsset* AssetDatabase::weather(u64 id) const { return const_cast<AssetDatabase*>(this)->weather(id); }

    u64 AssetDatabase::addAudioClip(const std::string& path, AudioClipAsset clip)
    {
        const u64 id = idFromPath(path);
        if (m_audioClips.contains(id)) return id;
        clip.id   = id;
        clip.path = path;
        if (clip.name.empty()) clip.name = std::filesystem::path(path).stem().string();
        m_audioOrder.push_back(id);
        m_audioClips.emplace(id, std::make_unique<AudioClipAsset>(std::move(clip)));
        return id;
    }

    u64 AssetDatabase::addScript(const std::string& path, ScriptAsset script)
    {
        const u64 id = idFromPath(path);
        if (auto it = m_scripts.find(id); it != m_scripts.end())
        {
            it->second->source = std::move(script.source);
            if (!script.filePath.empty()) it->second->filePath = std::move(script.filePath);
            return id;
        }
        script.id   = id;
        script.path = path;
        if (script.name.empty()) script.name = std::filesystem::path(path).stem().string();
        m_scriptOrder.push_back(id);
        m_scripts.emplace(id, std::make_unique<ScriptAsset>(std::move(script)));
        return id;
    }

    u64 AssetDatabase::addPrefab(const std::string& path, PrefabAsset prefab)
    {
        const u64 id = idFromPath(path);
        if (auto it = m_prefabs.find(id); it != m_prefabs.end())
        {
            it->second->json = std::move(prefab.json);
            if (!prefab.filePath.empty()) it->second->filePath = std::move(prefab.filePath);
            return id;
        }
        prefab.id   = id;
        prefab.path = path;
        if (prefab.name.empty()) prefab.name = std::filesystem::path(path).stem().string();
        m_prefabOrder.push_back(id);
        m_prefabs.emplace(id, std::make_unique<PrefabAsset>(std::move(prefab)));
        return id;
    }

    u64 AssetDatabase::addClass(const std::string& path, ClassAsset cls)
    {
        const u64 id = idFromPath(path);
        cls.id   = id;
        cls.path = path;
        if (cls.name.empty()) cls.name = std::filesystem::path(path).stem().string();
        std::unique_ptr<ClassAsset>& slot = m_entityClasses[id];
        if (!slot && !path.starts_with(entity::kDraftPrefix)) m_classOrder.push_back(id);
        slot = std::make_unique<ClassAsset>(std::move(cls));
        m_classLibrary->forget(id);
        return id;
    }

    void AssetDatabase::removeClass(u64 id)
    {
        m_classLibrary->forget(id);
        m_entityClasses.erase(id);
        std::erase(m_classOrder, id);
    }

    u64 AssetDatabase::addMaterialGraph(const std::string& path, MaterialGraphAsset graph)
    {
        const u64 id = idFromPath(path);
        if (auto it = m_materialGraphs.find(id); it != m_materialGraphs.end())
        {
            *it->second = std::move(graph);
            it->second->id   = id;
            it->second->path = path;
            return id;
        }
        graph.id   = id;
        graph.path = path;
        if (graph.name.empty()) graph.name = std::filesystem::path(path).stem().string();
        m_materialGraphOrder.push_back(id);
        m_materialGraphs.emplace(id, std::make_unique<MaterialGraphAsset>(std::move(graph)));
        return id;
    }

    u64 AssetDatabase::createMaterialGraph(const std::string& name)
    {
        std::string unique = name;
        for (u32 n = 2; m_materialGraphs.contains(idFromPath("project://graphs/" + unique)); ++n) unique = std::format("{} {}", name, n);
        MaterialGraphAsset g{};
        g.name = unique;
        g.nodes.push_back({ 1, MatNodeKind::PbrOutput, { 420.0f, 120.0f }, "PBR Output" });
        g.nodes.push_back({ 2, MatNodeKind::ConstantVec3, { 110.0f, 80.0f }, "Base Color", 0.0f, { 0.85f, 0.35f, 0.15f } });
        g.nodes.push_back({ 3, MatNodeKind::ConstantFloat, { 110.0f, 220.0f }, "Roughness", 0.35f });
        g.links.push_back({ 10, 2, 0, 1, 0 });
        g.links.push_back({ 11, 3, 0, 1, 2 });
        return addMaterialGraph("project://graphs/" + unique, std::move(g));
    }

    // =================================================================================
    // Lookup
    // =================================================================================
    const MeshAsset* AssetDatabase::mesh(u64 id) const
    {
        const auto it = m_meshes.find(id);
        return it != m_meshes.end() ? it->second.get() : nullptr;
    }

    void AssetDatabase::setClusterHierarchy(u64 id, std::shared_ptr<const ClusterHierarchy> hierarchy)
    {
        const auto it = m_meshes.find(id);
        if (it == m_meshes.end()) return;
        MeshAsset& m = *it->second;
        m.clusterHierarchy = std::move(hierarchy);
        if (!m.clusterHierarchy || m.clusterHierarchy->empty() || m.dagGroupCount != 0 || m.skinned) return;  // registered once
        registerHierarchy(m, *m.clusterHierarchy);
    }

    u64 AssetDatabase::addStreamedMesh(const std::string& path, const std::string& name, std::shared_ptr<ClusterPageSet> set, const std::string& file,
                                       u64 offset, u64 size, u64 pagesOffset)
    {
        const u64 id = idFromPath(path);
        if (m_meshes.contains(id)) return id;
        if (addMesh(path, name, std::move(set->proxy), false) != id) return 0;
        set->proxy = {};
        MeshAsset& m = *m_meshes.at(id);
        const u32 firstPage = m_clusterStreamer->add(id, *set, file, pagesOffset);
        if (firstPage == kInvalidIndex) return id;  // the proxy alone
        m.bounds         = set->bounds;
        m.sphere         = set->sphere;
        m.firstPage      = firstPage;
        m.pageFile       = file;
        m.pageFileOffset = offset;
        m.pageFileSize   = size;
        m.clusterHierarchy = std::shared_ptr<const ClusterHierarchy>(set, &set->hierarchy);
        m.clusterPages     = std::move(set);
        registerHierarchy(m, *m.clusterHierarchy);
        return id;
    }

    void AssetDatabase::registerHierarchy(MeshAsset& m, const ClusterHierarchy& h)
    {
        const ClusterPageSet* pages = m.clusterPages.get();
        const auto pageCode = [&](u32 group) { return pages && group != kClusterNone ? pages->groupPages[group] + m.firstPage : kInvalidIndex; };
        // T10.3: every cluster becomes a meshlet of the shared pool; groups and LOD bounds go to the DAG tables.
        m.dagMeshletOffset = static_cast<u32>(m_meshlets.size());
        m.dagClusterOffset = static_cast<u32>(m_dagClusters.size());
        m.dagGroupOffset   = static_cast<u32>(m_dagGroups.size());
        m.dagClusterCount  = static_cast<u32>(h.clusters.size());
        m.dagLevel0Clusters = 0;
        std::vector<u32> roots;
        for (u32 i = 0; i < h.clusters.size(); ++i)
        {
            const HierarchyCluster& c = h.clusters[i];
            Meshlet ml{};
            ml.vertexOffset   = static_cast<u32>(m_meshletVertices.size());
            ml.triangleOffset = static_cast<u32>(m_meshletTriangles.size());
            ml.vertexCount    = c.vertexCount;
            ml.triangleCount  = c.triangleCount;
            ml.sphere         = c.sphere;
            ml.cone           = c.cone;
            if (pages)
            {
                // Streamed: bit 31, the global page and the dword offset in it (WorldShared.hlsli OpenCluster).
                ml.vertexOffset   = 0x80000000u | ((m.firstPage + pages->clusterPages[i]) << kClusterPageDwordBits) | c.vertexOffset;
                ml.triangleOffset = c.triangleOffset;
            }
            else
            {
                for (u32 v = 0; v < c.vertexCount; ++v) m_meshletVertices.push_back(m.firstVertex + h.vertices[c.vertexOffset + v]);
                m_meshletTriangles.insert(m_meshletTriangles.end(), h.triangles.begin() + c.triangleOffset, h.triangles.begin() + c.triangleOffset + c.triangleCount);
            }
            m_meshlets.push_back(ml);
            m_dagClusters.push_back({ c.lodSphere, c.lodError, c.triangleCount, c.level, pageCode(c.generatingGroup) });
            if (c.level == 0) ++m.dagLevel0Clusters;
            if (c.group == kClusterNone) roots.push_back(i);
        }
        for (u32 gi = 0; gi < h.groups.size(); ++gi)
        {
            const ClusterGroup& g = h.groups[gi];
            m_dagGroups.push_back({ g.lodSphere, g.error, static_cast<u32>(m_dagMembers.size()), g.memberCount, pageCode(gi) });
            m_dagMembers.insert(m_dagMembers.end(), h.groupMembers.begin() + g.firstMember, h.groupMembers.begin() + g.firstMember + g.memberCount);
        }
        // The roots have no parent: a pseudo-group whose error never fits a threshold.
        m_dagGroups.push_back({ m.sphere, 3.0e38f, static_cast<u32>(m_dagMembers.size()), static_cast<u32>(roots.size()), kInvalidIndex });
        m_dagMembers.insert(m_dagMembers.end(), roots.begin(), roots.end());
        m.dagGroupCount   = static_cast<u32>(h.groups.size()) + 1;
        m.maxMeshletCount = (std::max)(m.maxMeshletCount, m.dagClusterCount);
        m_meshletsDirty = true;
        m_dagDirty      = true;
    }


    MaterialAsset* AssetDatabase::material(u64 id)
    {
        const auto it = m_materials.find(id);
        return it != m_materials.end() ? it->second.get() : nullptr;
    }

    const TextureAsset* AssetDatabase::texture(u64 id) const
    {
        const auto it = m_textures.find(id);
        return it != m_textures.end() ? it->second.get() : nullptr;
    }

    const SkeletonAsset* AssetDatabase::skeleton(u64 id) const
    {
        const auto it = m_skeletons.find(id);
        return it != m_skeletons.end() ? it->second.get() : nullptr;
    }

    AnimClipAsset* AssetDatabase::editAnimClip(u64 id)
    {
        const auto it = m_animClips.find(id);
        return it != m_animClips.end() ? it->second.get() : nullptr;
    }

    const AnimClipAsset* AssetDatabase::animClip(u64 id) const
    {
        const auto it = m_animClips.find(id);
        return it != m_animClips.end() ? it->second.get() : nullptr;
    }

    AnimGraphAsset* AssetDatabase::animGraph(u64 id)
    {
        const auto it = m_animGraphs.find(id);
        return it != m_animGraphs.end() ? it->second.get() : nullptr;
    }

    const AnimGraphAsset* AssetDatabase::animGraph(u64 id) const
    {
        const auto it = m_animGraphs.find(id);
        return it != m_animGraphs.end() ? it->second.get() : nullptr;
    }

    const AudioClipAsset* AssetDatabase::audioClip(u64 id) const
    {
        const auto it = m_audioClips.find(id);
        return it != m_audioClips.end() ? it->second.get() : nullptr;
    }

    ScriptAsset* AssetDatabase::script(u64 id)
    {
        const auto it = m_scripts.find(id);
        return it != m_scripts.end() ? it->second.get() : nullptr;
    }

    PrefabAsset* AssetDatabase::prefab(u64 id)
    {
        const auto it = m_prefabs.find(id);
        return it != m_prefabs.end() ? it->second.get() : nullptr;
    }

    ClassAsset* AssetDatabase::entityClass(u64 id)
    {
        const auto it = m_entityClasses.find(id);
        return it != m_entityClasses.end() ? it->second.get() : nullptr;
    }

    MaterialGraphAsset* AssetDatabase::materialGraph(u64 id)
    {
        const auto it = m_materialGraphs.find(id);
        return it != m_materialGraphs.end() ? it->second.get() : nullptr;
    }

    const MaterialGraphAsset* AssetDatabase::materialGraph(u64 id) const
    {
        const auto it = m_materialGraphs.find(id);
        return it != m_materialGraphs.end() ? it->second.get() : nullptr;
    }

    std::string AssetDatabase::pathOf(u64 id) const
    {
        if (auto it = m_meshes.find(id); it != m_meshes.end()) return it->second->path;
        if (auto it = m_materials.find(id); it != m_materials.end()) return it->second->path;
        if (auto it = m_textures.find(id); it != m_textures.end()) return it->second->path;
        if (auto it = m_skeletons.find(id); it != m_skeletons.end()) return it->second->path;
        if (auto it = m_animClips.find(id); it != m_animClips.end()) return it->second->path;
        if (auto it = m_animGraphs.find(id); it != m_animGraphs.end()) return it->second->path;
        if (auto it = m_effects.find(id); it != m_effects.end()) return it->second->path;
        if (auto it = m_sounds.find(id); it != m_sounds.end()) return it->second->path;
        if (auto it = m_sprites.find(id); it != m_sprites.end()) return it->second->path;
        if (auto it = m_weathers.find(id); it != m_weathers.end()) return it->second->path;
        if (auto it = m_audioClips.find(id); it != m_audioClips.end()) return it->second->path;
        if (auto it = m_scripts.find(id); it != m_scripts.end()) return it->second->path;
        if (auto it = m_prefabs.find(id); it != m_prefabs.end()) return it->second->path;
        if (auto it = m_entityClasses.find(id); it != m_entityClasses.end()) return it->second->path;
        if (auto it = m_materialGraphs.find(id); it != m_materialGraphs.end()) return it->second->path;
        return {};
    }

    std::string AssetDatabase::nameOf(u64 id) const
    {
        if (auto it = m_meshes.find(id); it != m_meshes.end()) return it->second->name;
        if (auto it = m_materials.find(id); it != m_materials.end()) return it->second->name;
        if (auto it = m_textures.find(id); it != m_textures.end()) return it->second->name;
        if (auto it = m_skeletons.find(id); it != m_skeletons.end()) return it->second->name;
        if (auto it = m_animClips.find(id); it != m_animClips.end()) return it->second->name;
        if (auto it = m_animGraphs.find(id); it != m_animGraphs.end()) return it->second->name;
        if (auto it = m_effects.find(id); it != m_effects.end()) return it->second->name;
        if (auto it = m_sounds.find(id); it != m_sounds.end()) return it->second->name;
        if (auto it = m_sprites.find(id); it != m_sprites.end()) return it->second->name;
        if (auto it = m_weathers.find(id); it != m_weathers.end()) return it->second->name;
        if (auto it = m_audioClips.find(id); it != m_audioClips.end()) return it->second->name;
        if (auto it = m_scripts.find(id); it != m_scripts.end()) return it->second->name;
        if (auto it = m_prefabs.find(id); it != m_prefabs.end()) return it->second->name;
        if (auto it = m_entityClasses.find(id); it != m_entityClasses.end()) return it->second->name;
        if (auto it = m_materialGraphs.find(id); it != m_materialGraphs.end()) return it->second->name;
        return id ? "<missing>" : "None";
    }

    AssetKind AssetDatabase::kindOf(u64 id) const
    {
        if (m_meshes.contains(id)) return AssetKind::Mesh;
        if (m_materials.contains(id)) return AssetKind::Material;
        if (m_textures.contains(id)) return AssetKind::Texture;
        if (m_skeletons.contains(id)) return AssetKind::Skeleton;
        if (m_animClips.contains(id)) return AssetKind::AnimClip;
        if (m_animGraphs.contains(id)) return AssetKind::AnimGraph;
        if (m_effects.contains(id)) return AssetKind::Effect;
        if (m_sounds.contains(id)) return AssetKind::Sound;
        if (m_sprites.contains(id)) return AssetKind::Sprite;
        if (m_weathers.contains(id)) return AssetKind::Weather;
        if (m_audioClips.contains(id)) return AssetKind::Audio;
        if (m_scripts.contains(id)) return AssetKind::Script;
        if (m_prefabs.contains(id)) return AssetKind::Prefab;
        if (m_entityClasses.contains(id)) return AssetKind::Class;
        if (m_materialGraphs.contains(id)) return AssetKind::MaterialGraph;
        return AssetKind::Any;
    }

    u64 AssetDatabase::resolve(const std::string& path, AssetKind kind)
    {
        const u64 id = idFromPath(path);
        if (m_meshes.contains(id) || m_materials.contains(id) || m_textures.contains(id) ||
            m_skeletons.contains(id) || m_animClips.contains(id) || m_animGraphs.contains(id) || m_effects.contains(id) || m_sounds.contains(id) || m_sprites.contains(id) || m_weathers.contains(id) || m_audioClips.contains(id) ||
            m_scripts.contains(id) || m_prefabs.contains(id) || m_materialGraphs.contains(id) || m_entityClasses.contains(id))
            return id;
        if (kind == AssetKind::Class)
        {
            if (const u64 cls = entity::loadClassFile(*this, std::string(path))) return cls;
        }
        if (kind == AssetKind::Script)
        {
            if (const u64 script = script::loadScriptFile(*this, std::string(path))) return script;
        }
        if (path.starts_with("live://")) return liveTexture(path);  // T26.9
        if (path.ends_with(".achanim"))
        {
            if (const u64 clip = anim::loadAnimClipFile(*this, path)) return clip;
        }
        if (path.ends_with(".achanimgraph") || kind == AssetKind::AnimGraph)
        {
            if (const u64 graph = anim::loadAnimGraphFile(*this, path)) return graph;
        }

        if (path.ends_with(vfx::kEffectExtension) || kind == AssetKind::Effect)
        {
            if (const u64 effect = vfx::loadEffectFile(*this, path)) return effect;
        }
        if (path.ends_with(audio::kSoundExtension) || path.ends_with(audio::kMusicExtension) || path.ends_with(audio::kMixExtension))  // T25.6
        {
            if (const u64 sound = audio::loadSoundFile(*this, path)) return sound;
        }
        if (path.ends_with(world::kSpriteExtension) || kind == AssetKind::Sprite)  // T25.7
        {
            if (const u64 sprite = world::loadSpriteFile(*this, path)) return sprite;
        }
        if (path.ends_with(world::kWeatherExtension) || kind == AssetKind::Weather)  // T26.1
        {
            if (const u64 weather = world::loadWeatherFile(*this, path)) return weather;
        }
        if (audio::isSoundFile(path))
        {
            if (const u64 clip = audio::loadSoundClip(*this, path)) return clip;
        }

        // Imported sub-asset: "<file>.gltf#..." -> import the file once, then retry.
        const auto hash = path.find('#');
        const std::string file = path.substr(0, hash);
        if (!m_importedFiles.contains(file))
        {
            const std::string ext = std::filesystem::path(file).extension().string();
            if (ext == ".gltf" || ext == ".glb" || ext == ".GLTF" || ext == ".GLB")
            {
                m_importedFiles[file] = true;
                (void)importGltf(file);
                if (m_meshes.contains(id) || m_materials.contains(id) || m_textures.contains(id) || m_skeletons.contains(id) || m_animClips.contains(id)) return id;
            }
            else if (world::isLightProfile(file))  // T26.8
            {
                if (const u64 profile = world::loadLightProfile(*this, file)) return profile;
            }
            else if (kind == AssetKind::Texture)
            {
                std::error_code ec;
                if (std::filesystem::exists(file, ec) || std::filesystem::exists(m_contentRoot + file, ec)) return loadTextureFile(file, path.find("#linear") == std::string::npos);
            }
        }
        if (path.starts_with("builtin://") && (world::loadBuiltinCreature(*this, id) || world::loadBuiltinTree(*this, id))) return id;  // made when first asked for
        if (path.starts_with("generated://building/")) return 0;  // T25.3: made from the scene, given to its entity again
        ACH_LOG_WARN("Assets", "Unresolved asset reference '{}'.", path);
        return 0;
    }

    JsonValue AssetDatabase::serializeMaterials() const
    {
        JsonValue::Array arr;
        for (u64 id : m_materialOrder)
        {
            const MaterialAsset& m = *m_materials.at(id);
            if (m.path.starts_with("generated://") || m.path.starts_with("project://materials/Terrain_") || m.path.starts_with("project://materials/LargeTerrain_")) continue;  // made by their components
            JsonValue::Object o;
            o["path"] = m.path;
            o["data"] = reflect::toJson(materialType(), &m, &m_resolver);
            arr.push_back(JsonValue(std::move(o)));
        }
        return JsonValue(std::move(arr));
    }

    void AssetDatabase::deserializeMaterials(const JsonValue& json, bool fromTexturePak)
    {
        for (const JsonValue& e : json.asArray())
        {
            const std::string path = e["path"].asString();
            if (path.empty()) continue;
            // A self-contained pak already mounted its dependencies. Avoid reimporting a source glTF.
            u64 id = fromTexturePak ? 0 : resolve(path, AssetKind::Material);
            if (!id) id = addMaterial(path, MaterialAsset{});
            if (MaterialAsset* m = material(id)) reflect::fromJson(materialType(), m, e["data"], &m_resolver);
        }
    }

    AssetDatabase::GpuTables AssetDatabase::buildFrameTables()
    {
        if (m_verticesWanted > 0) growVertexPool();
        m_streamer->update();
        m_clusterStreamer->update();

        std::vector<GpuMesh> meshes;
        meshes.reserve(m_meshOrder.size());
        for (u64 id : m_meshOrder)
        {
            MeshAsset& m = *m_meshes.at(id);
            m.tableIndex = static_cast<u32>(meshes.size());
            for (const MeshLod& l : m.lods)
            {
                const bool dag = &l == &m.lods.front() && m.dagGroupCount > 0;
                meshes.push_back({ l.indexCount, l.firstIndex, m.firstVertex, l.meshletCount, m.sphere, l.firstMeshlet, m.vertexCount, { 0, 0 },
                                   { dag ? m.dagGroupOffset : 0u, dag ? m.dagGroupCount : 0u, dag ? m.dagClusterOffset : 0u, dag ? m.dagMeshletOffset : 0u } });
            }
        }

        auto texSrv = [this](const AssetRef& r) {
            const TextureAsset* t = texture(r.id);
            return t ? t->srv : kInvalidIndex;
        };
        auto texSlot = [this](const AssetRef& r) {
            const TextureAsset* t = texture(r.id);
            return t ? t->streamSlot : kInvalidIndex;
        };
        std::vector<GpuMaterial> materials;
        m_tableOrder.assign(m_materialOrder.begin(), m_materialOrder.end());
        m_tableOrder.insert(m_tableOrder.end(), m_ownMaterials.begin(), m_ownMaterials.end());
        materials.reserve(m_tableOrder.size());
        bool cutouts = false;
        for (u64 id : m_tableOrder)
        {
            MaterialAsset& m = *m_materials.at(id);
            m.tableIndex = static_cast<u32>(materials.size());
            GpuMaterial g{};
            g.baseColor      = Vec4(m.baseColor, m.opacity);
            g.metallic       = m.metallic;
            g.roughness      = (std::max)(m.roughness, 0.02f);
            g.normalStrength = m.normalStrength;
            g.uvScale        = m.uvScale;
            g.emissive       = m.emissive * m.emissiveIntensity;
            g.baseColorTex   = texSrv(m.baseColorTexture);
            g.normalTex      = texSrv(m.normalTexture);
            g.mrTex          = texSrv(m.metallicRoughnessTexture);
            g.emissiveTex    = texSrv(m.emissiveTexture);
            const u32 rawModel = static_cast<u32>(m.shadingModel);
            const u32 effectiveModel = rawModel < static_cast<u32>(ShadingModel::Count) ? rawModel : 0u;
            const bool cut       = isCutout(&m);
            cutouts             |= cut;
            g.flags              = (m.flags & 0xF7u) | (cut ? 8u : 0u) | ((effectiveModel & 0xFu) << 8u);  // bit3: kMaterialCutout
            g.baseColorSlot      = texSlot(m.baseColorTexture);
            g.normalSlot         = texSlot(m.normalTexture);
            g.mrSlot             = texSlot(m.metallicRoughnessTexture);
            g.emissiveSlot       = texSlot(m.emissiveTexture);
            g.shadingModel       = effectiveModel;
            g.clearCoat          = std::clamp(m.clearCoat, 0.0f, 1.0f);
            g.clearCoatRoughness = std::clamp(m.clearCoatRoughness, 0.03f, 1.0f);
            g.anisotropy         = std::clamp(m.anisotropy, -1.0f, 1.0f);
            g.sheenColor         = Vec3(std::clamp(m.sheenColor.x, 0.0f, 1.0f), std::clamp(m.sheenColor.y, 0.0f, 1.0f), std::clamp(m.sheenColor.z, 0.0f, 1.0f));
            g.sheenRoughness     = std::clamp(m.sheenRoughness, 0.05f, 1.0f);
            g.subsurfaceColor    = Vec3(std::clamp(m.subsurfaceColor.x, 0.0f, 1.0f), std::clamp(m.subsurfaceColor.y, 0.0f, 1.0f), std::clamp(m.subsurfaceColor.z, 0.0f, 1.0f));
            // Translucent materials reuse the subsurfaceRadius slot for the refraction thickness (T8.3).
            g.subsurfaceRadius   = m.translucent ? std::clamp(m.refractionThickness, 0.0f, 1.0f) : std::clamp(m.subsurfaceRadius, 0.0f, 1.0f);
            g.anisotropyRotation = m.anisotropyRotation;
            if (effectiveModel == static_cast<u32>(ShadingModel::Eye))  // T13.2
            {
                g.clearCoat          = std::clamp(m.limbalDarkening, 0.0f, 1.0f);
                g.clearCoatRoughness = std::clamp(m.corneaRoughness, 0.03f, 1.0f);
                g.anisotropy         = std::clamp(m.irisAngle, 5.0f, 60.0f) * kPi / 180.0f;
                g.anisotropyRotation = std::clamp(m.irisDepth, 0.0f, 0.5f);
                g.sheenColor         = Vec3(0.0f, 0.0f, std::clamp(m.cavityStrength, 0.0f, 1.0f));
            }
            if (effectiveModel == static_cast<u32>(ShadingModel::Subsurface))  // T13.1: see Material in WorldShared.hlsli
            {
                g.clearCoat          = std::clamp(m.secondLobe, 0.0f, 1.0f);
                g.clearCoatRoughness = std::clamp(m.secondLobeRoughness, 0.2f, 1.0f);
                g.anisotropy         = std::clamp(m.detailNormalStrength, 0.0f, 2.0f);
                g.anisotropyRotation = std::clamp(m.detailNormalScale, 0.01f, 1000.0f);
                g.sheenColor         = Vec3(std::bit_cast<f32>(texSrv(m.detailNormalTexture)), std::bit_cast<f32>(texSlot(m.detailNormalTexture)), std::clamp(m.cavityStrength, 0.0f, 1.0f));
            }
            g.porosity           = m.porosity < 0.0f
                ? (1.0f - std::clamp(m.metallic, 0.0f, 1.0f)) * std::clamp((m.roughness - 0.15f) / 0.75f, 0.0f, 1.0f)
                : std::clamp(m.porosity, 0.0f, 1.0f);
            g.thicknessTex       = texSrv(m.thicknessTexture);
            g.thicknessSlot      = texSlot(m.thicknessTexture);
            g.heightTex          = texSrv(m.heightTexture);
            g.heightSlot         = texSlot(m.heightTexture);
            g.heightScale        = std::clamp(m.heightScale, 0.0f, 0.2f);
            g.layerWeight        = std::clamp(m.layerWeight, 0.0f, 1.0f);
            materials.push_back(g);
        }

        if (m_meshletsDirty) uploadMeshlets();
        if (m_dagDirty) uploadClusterDag();
        if (m_skinWeightsDirty) uploadSkinWeights();

        GpuTables t{};
        t.cutouts = cutouts;
        if (m_meshletBuffer.isValid())
        {
            t.meshletSrv         = m_device.get(m_meshletBuffer).srv;
            t.meshletVertexSrv   = m_device.get(m_meshletVertexBuffer).srv;
            t.meshletTriangleSrv = m_device.get(m_meshletTriangleBuffer).srv;
        }
        if (m_skinWeightBuffer.isValid()) t.skinWeightSrv = m_device.get(m_skinWeightBuffer).srv;
        if (m_dagGroupBuffer.isValid())
        {
            t.dagGroupSrv   = m_device.get(m_dagGroupBuffer).srv;
            t.dagMemberSrv  = m_device.get(m_dagMemberBuffer).srv;
            t.dagClusterSrv = m_device.get(m_dagClusterBuffer).srv;
        }
        if (m_clusterStreamer->active())
        {
            t.clusterPoolSrv      = m_clusterStreamer->poolSrv();
            t.clusterPageTableSrv = m_clusterStreamer->tableSrv();
        }
        t.meshTableSrv     = m_device.uploadFrameStructured(meshes.data(), static_cast<u32>(meshes.size()));
        t.materialTableSrv = m_device.uploadFrameStructured(materials.data(), static_cast<u32>(materials.size()));
        t.streamResidencySrv = m_streamer->residencySrv();
        t.streamTileSrv      = m_streamer->tileTableSrv();

        // Shading bins grouped by shader permutation (0..7 built-in, then custom MaterialGraph):
        //   0: Standard untextured, 1: Standard textured,
        //   2: ClearCoat, 3: Cloth, 4: Anisotropic, 5: Subsurface, 6: TwoSidedFoliage, 7: Hair,
        //   8: custom MaterialGraph (one indirect dispatch per bin).
        std::vector<u32> bins(materials.size());
        u32 next = 0;
        for (u32 pass = 0; pass <= kShadePermCount; ++pass)
        {
            for (u32 i = 0; i < materials.size(); ++i)
            {
                const MaterialAsset& ma = *m_materials.at(m_tableOrder[i]);
                const bool hasGraph = ma.materialGraph.isValid() && m_materialGraphs.contains(ma.materialGraph.id);
                const GpuMaterial& g = materials[i];
                if (pass == kShadePermCount)
                {
                    if (hasGraph)
                    {
                        t.customGraphBins.emplace_back(next, ma.materialGraph.id);
                        bins[i] = next++;
                    }
                    continue;
                }
                if (hasGraph) continue;
                const bool textured = g.baseColorTex != kInvalidIndex || g.normalTex != kInvalidIndex || g.mrTex != kInvalidIndex ||
                                      g.emissiveTex != kInvalidIndex || g.thicknessTex != kInvalidIndex || g.heightTex != kInvalidIndex;
                u32 perm = 0;
                if (g.shadingModel == 0u) perm = textured ? 1u : 0u;
                else if (g.shadingModel == static_cast<u32>(ShadingModel::Eye)) perm = 5;  // with Subsurface (T13.2)
                else perm = 1u + g.shadingModel;  // 1..6 -> perm 2..7
                if (perm == pass) bins[i] = next++;
            }
            if (pass < kShadePermCount) t.permEnd[pass] = next;
        }
        t.binSplit       = t.permEnd[0];
        t.customBinStart = t.permEnd[kShadePermCount - 1];
        t.extendedBins   = t.permEnd[kShadePermCount - 1] - t.permEnd[1];
        t.materialCount  = static_cast<u32>(materials.size());
        t.rareModels     = t.permEnd[5] > t.permEnd[1] || t.permEnd[7] > t.permEnd[6];
        for (const GpuMaterial& g : materials)
            if (g.layerWeight > 0.0f || (g.heightTex != kInvalidIndex && g.heightScale > 0.0f)) t.layeredMaterials = true;
        t.materialBinSrv = m_device.uploadFrameStructured(bins.data(), static_cast<u32>(bins.size()));
        // T19.1: permutations 0, 1 and 6 (Standard, foliage) in bin 0, bin 1 for those under fur (MaterialBinOf), the rest behind them.
        const auto simple = [&](u32 bin) { return bin < t.permEnd[1] || (bin >= t.permEnd[5] && bin < t.permEnd[6]); };
        const auto grouped = [&](u32 bin) { return bin >= t.permEnd[6] ? bin - t.permEnd[1] - (t.permEnd[6] - t.permEnd[5]) + 2u : bin - t.permEnd[1] + 2u; };
        for (u32& b : bins) b = simple(b) ? 0u : grouped(b);
        t.grouped.srv   = m_device.uploadFrameStructured(bins.data(), static_cast<u32>(bins.size()));
        t.grouped.count = grouped(next);
        for (u32 p = 0; p < kShadePermCount; ++p) t.grouped.permEnd[p] = p < 2 ? p + 1u : p == 6 ? grouped(t.permEnd[5]) : grouped(t.permEnd[p]);
        for (const auto& [bin, graph] : t.customGraphBins) t.grouped.graphs.emplace_back(grouped(bin), graph);
        return t;
    }

    AssetDatabaseStats AssetDatabase::stats() const
    {
        AssetDatabaseStats s{};
        s.meshes    = static_cast<u32>(m_meshes.size());
        s.materials = static_cast<u32>(m_materials.size());
        s.textures  = static_cast<u32>(m_textures.size());
        s.verticesCapacity = m_vertexAlloc.capacity();
        s.verticesUsed     = m_vertexAlloc.capacity() - m_vertexAlloc.freeUnits();
        s.indicesCapacity  = m_indexAlloc.capacity();
        s.indicesUsed      = m_indexAlloc.capacity() - m_indexAlloc.freeUnits();
        s.meshlets         = static_cast<u32>(m_meshlets.size());
        for (const auto& [id, m] : m_meshes) s.meshLods += static_cast<u32>(m->lods.size() > 1 ? m->lods.size() - 1 : 0);
        return s;
    }

    // =================================================================================
    // Meshlets
    // =================================================================================
    // Greedy builder in index order (geometry from glTF exporters and our primitives is already
    // reasonably vertex-cache ordered): a triangle joins the current meshlet if its new vertices
    // still fit, otherwise the meshlet is closed. Then bounds + normal cone per meshlet.
    void AssetDatabase::buildLods(MeshAsset& mesh, const MeshData& data)
    {
        constexpr u32 kMinTriangles = 256;  // below this an LOD chain is not worth its draws
        if (data.indices.size() / 3 < kMinTriangles) return;
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<Vec3> positions(data.vertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = data.vertices[i].position;

        // Chain: each level halves the previous one; stop when the reduction stalls.
        std::vector<u32> current = data.indices;
        f32 error = 0.0f;
        while (mesh.lods.size() < kMaxMeshLods && current.size() / 3 >= 64)
        {
            SimplifyResult r = simplifyMesh(positions, current, current.size() / 2, 0.0f);
            if (r.indices.empty() || r.indices.size() > current.size() * 85 / 100) break;
            error = (std::max)(error, r.error);

            if (!addLod(mesh, data, r.indices, error)) break;
            current = std::move(r.indices);
        }
        if (mesh.lods.size() > 1)
        {
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::string chain;
            for (const MeshLod& l : mesh.lods) chain += std::format("{}{}", chain.empty() ? "" : " / ", l.indexCount / 3);
            ACH_LOG_INFO("Assets", "LODs for '{}': {} triangles, max error {:.4f}, built in {:.0f} ms.", mesh.name, chain,
                mesh.lods.back().error, ms);
        }
    }

    bool AssetDatabase::addLod(MeshAsset& mesh, const MeshData& data, const std::vector<u32>& indices, f32 error)
    {
        if (indices.empty() || mesh.lods.size() >= kMaxMeshLods) return false;
        MeshLod lod{};
        lod.indexAlloc = allocateIndices(indices.size());
        if (!lod.indexAlloc.isValid())
        {
            ACH_LOG_WARN("Assets", "Index pool exhausted while building LODs for '{}'.", mesh.path);
            return false;
        }
        lod.firstIndex = lod.indexAlloc.offset;
        lod.indexCount = static_cast<u32>(indices.size());
        lod.error      = error;
        lod.vertexCount = *std::max_element(indices.begin(), indices.end()) + 1;
        if (mesh.skinned && mesh.lods[mesh.rayLod].indexCount / 3 > 12000) mesh.rayLod = static_cast<u32>(mesh.lods.size());  // T13.7: finer than that no ray tells
        buildMeshlets(mesh, data, indices, lod.firstMeshlet, lod.meshletCount);
        m_device.uploads().uploadBuffer(m_indexBuffer, static_cast<u64>(lod.firstIndex) * sizeof(u32), indices.data(), indices.size() * sizeof(u32));
        mesh.maxMeshletCount = (std::max)(mesh.maxMeshletCount, lod.meshletCount);
        mesh.lods.push_back(lod);
        return true;
    }

    void AssetDatabase::buildMeshlets(const MeshAsset& mesh, const MeshData& data, const std::vector<u32>& indices, u32& firstMeshlet,
                                      u32& meshletCount)
    {
        firstMeshlet = static_cast<u32>(m_meshlets.size());
        std::vector<i32> slot(data.vertices.size(), -1);
        std::vector<u32> local;          // local -> mesh vertex
        std::vector<u32> tris;           // packed local triangles
        local.reserve(kMeshletMaxVertices);
        tris.reserve(kMeshletMaxTriangles);

        auto flush = [&]() {
            if (tris.empty()) return;
            Meshlet m{};
            m.vertexOffset   = static_cast<u32>(m_meshletVertices.size());
            m.triangleOffset = static_cast<u32>(m_meshletTriangles.size());
            m.vertexCount    = static_cast<u32>(local.size());
            m.triangleCount  = static_cast<u32>(tris.size());

            AABB box{};
            for (u32 v : local) box.expand(data.vertices[v].position);
            const Vec3 c = box.center();
            f32 r2 = 0.0f;
            for (u32 v : local) r2 = (std::max)(r2, (data.vertices[v].position - c).lengthSq());
            m.sphere = Vec4(c, std::sqrt(r2));

            // Normal cone from the triangle normals.
            std::vector<Vec3> normals;
            normals.reserve(tris.size());
            Vec3 axis{ 0, 0, 0 };
            for (u32 t : tris)
            {
                const Vec3& p0 = data.vertices[local[t & 0xFF]].position;
                const Vec3& p1 = data.vertices[local[(t >> 8) & 0xFF]].position;
                const Vec3& p2 = data.vertices[local[(t >> 16) & 0xFF]].position;
                const Vec3 n = Vec3::cross(p1 - p0, p2 - p0);
                const f32 len = n.length();
                if (len < 1e-12f) continue;
                normals.push_back(n / len);
                axis += n / len;
            }
            f32 cutoff = 2.0f;  // never cull
            if (!normals.empty() && axis.length() > 1e-4f)
            {
                axis = axis.normalized();
                f32 minDot = 1.0f;
                for (const Vec3& n : normals) minDot = (std::min)(minDot, Vec3::dot(n, axis));
                if (minDot > 0.1f) cutoff = std::sqrt(1.0f - minDot * minDot);
            }
            // The face winding of our geometry is clockwise in a left-handed frame, so the
            // geometric normal from (p1-p0)x(p2-p0) points outward when viewed from the front.
            m.cone = Vec4(axis, cutoff);

            for (u32 v : local) m_meshletVertices.push_back(mesh.firstVertex + v);
            m_meshletTriangles.insert(m_meshletTriangles.end(), tris.begin(), tris.end());
            m_meshlets.push_back(m);
            for (u32 v : local) slot[v] = -1;
            local.clear();
            tris.clear();
        };

        for (usize i = 0; i + 2 < indices.size(); i += 3)
        {
            const u32 idx[3] = { indices[i], indices[i + 1], indices[i + 2] };
            u32 fresh = 0;
            for (u32 k = 0; k < 3; ++k) fresh += slot[idx[k]] < 0 ? 1u : 0u;
            if (idx[0] == idx[1] || idx[1] == idx[2] || idx[0] == idx[2]) fresh = (std::min)(fresh, 2u);
            if (local.size() + fresh > kMeshletMaxVertices || tris.size() >= kMeshletMaxTriangles) flush();
            u32 packed = 0;
            for (u32 k = 0; k < 3; ++k)
            {
                if (slot[idx[k]] < 0)
                {
                    slot[idx[k]] = static_cast<i32>(local.size());
                    local.push_back(idx[k]);
                }
                packed |= static_cast<u32>(slot[idx[k]]) << (8 * k);
            }
            tris.push_back(packed);
        }
        flush();
        meshletCount = static_cast<u32>(m_meshlets.size()) - firstMeshlet;
        m_meshletsDirty = true;
    }

    void AssetDatabase::uploadMeshlets()
    {
        auto ensure = [this](gfx::BufferHandle& h, u64 bytes, u32 stride, const char* name) {
            const u64 need = (std::max<u64>)(bytes, stride);
            if (h.isValid() && m_device.get(h).desc.size >= need) return;
            if (h.isValid()) m_device.destroy(h);
            u64 cap = 64 * 1024;
            while (cap < need) cap *= 2;
            gfx::BufferDesc d{};
            d.size   = cap;
            d.stride = stride;
            d.usage  = gfx::BufferUsage::ShaderResource;
            d.name   = name;
            h = m_device.createBuffer(d);
        };
        ensure(m_meshletBuffer, m_meshlets.size() * sizeof(Meshlet), sizeof(Meshlet), "GeometryPool.Meshlets");
        ensure(m_meshletVertexBuffer, m_meshletVertices.size() * 4, 4, "GeometryPool.MeshletVertices");
        ensure(m_meshletTriangleBuffer, m_meshletTriangles.size() * 4, 4, "GeometryPool.MeshletTriangles");
        auto& up = m_device.uploads();
        up.uploadBuffer(m_meshletBuffer, 0, m_meshlets.data(), m_meshlets.size() * sizeof(Meshlet));
        up.uploadBuffer(m_meshletVertexBuffer, 0, m_meshletVertices.data(), m_meshletVertices.size() * 4);
        up.uploadBuffer(m_meshletTriangleBuffer, 0, m_meshletTriangles.data(), m_meshletTriangles.size() * 4);
        m_meshletsDirty = false;
        ACH_LOG_INFO("Assets", "Meshlets: {} meshlets, {} vertex refs, {} triangles uploaded.", m_meshlets.size(), m_meshletVertices.size(),
            m_meshletTriangles.size());
    }

    void AssetDatabase::uploadClusterDag()
    {
        auto upload = [this](gfx::BufferHandle& h, const void* data, u64 bytes, u32 stride, const char* name) {
            const u64 need = (std::max<u64>)(bytes, stride);
            if (!h.isValid() || m_device.get(h).desc.size < need)
            {
                if (h.isValid()) m_device.destroy(h);
                u64 cap = 64 * 1024;
                while (cap < need) cap *= 2;
                gfx::BufferDesc d{};
                d.size   = cap;
                d.stride = stride;
                d.usage  = gfx::BufferUsage::ShaderResource;
                d.name   = name;
                h = m_device.createBuffer(d);
            }
            if (bytes) m_device.uploads().uploadBuffer(h, 0, data, bytes);
        };
        upload(m_dagGroupBuffer, m_dagGroups.data(), m_dagGroups.size() * sizeof(DagGroupGpu), sizeof(DagGroupGpu), "ClusterDag.Groups");
        upload(m_dagMemberBuffer, m_dagMembers.data(), m_dagMembers.size() * 4, 4, "ClusterDag.Members");
        upload(m_dagClusterBuffer, m_dagClusters.data(), m_dagClusters.size() * sizeof(DagClusterGpu), sizeof(DagClusterGpu), "ClusterDag.Clusters");
        m_dagDirty = false;
        ACH_LOG_INFO("Assets", "Cluster DAG: {} groups, {} clusters uploaded.", m_dagGroups.size(), m_dagClusters.size());
    }

    void AssetDatabase::uploadSkinWeights()
    {
        if (m_skinWeights.empty()) return;
        const u64 need = m_skinWeights.size() * sizeof(SkinWeight);
        if (!m_skinWeightBuffer.isValid() || m_device.get(m_skinWeightBuffer).desc.size < need)
        {
            if (m_skinWeightBuffer.isValid()) m_device.destroy(m_skinWeightBuffer);
            u64 cap = 64 * 1024;
            while (cap < need) cap *= 2;
            gfx::BufferDesc d{};
            d.size   = cap;
            d.stride = sizeof(SkinWeight);
            d.usage  = gfx::BufferUsage::ShaderResource;
            d.name   = "GeometryPool.SkinWeights";
            m_skinWeightBuffer = m_device.createBuffer(d);
            m_skinDirtyFrom = 0;
            m_skinDirtyTo   = static_cast<u32>(m_skinWeights.size());
        }
        m_skinDirtyTo = (std::min)(m_skinDirtyTo, static_cast<u32>(m_skinWeights.size()));
        if (m_skinDirtyFrom < m_skinDirtyTo)
            m_device.uploads().uploadBuffer(m_skinWeightBuffer, static_cast<u64>(m_skinDirtyFrom) * sizeof(SkinWeight), &m_skinWeights[m_skinDirtyFrom], static_cast<u64>(m_skinDirtyTo - m_skinDirtyFrom) * sizeof(SkinWeight));
        m_skinDirtyFrom    = ~0u;
        m_skinDirtyTo      = 0;
        m_skinWeightsDirty = false;
    }

    // =================================================================================
    // Built-in content
    // =================================================================================
    void AssetDatabase::createBuiltins()
    {
        cube     = addMesh("builtin://mesh/cube", "Cube", primitives::cube());
        sphere   = addMesh("builtin://mesh/sphere", "Sphere", primitives::sphere());
        plane    = addMesh("builtin://mesh/plane", "Plane", primitives::plane(8));
        cylinder = addMesh("builtin://mesh/cylinder", "Cylinder", primitives::cylinder());
        cone     = addMesh("builtin://mesh/cone", "Cone", primitives::cone());
        torus    = addMesh("builtin://mesh/torus", "Torus", primitives::torus());

        // 2-tone checker for prototyping ("grid" material).
        {
            constexpr u32 n = 256;
            std::vector<u8> px(n * n * 4);
            for (u32 y = 0; y < n; ++y)
            {
                for (u32 x = 0; x < n; ++x)
                {
                    const bool a = ((x / 32) + (y / 32)) % 2 == 0;
                    const bool line = (x % 128) < 2 || (y % 128) < 2;
                    const u8 v = line ? 210 : (a ? 160 : 128);
                    u8* p = &px[(static_cast<usize>(y) * n + x) * 4];
                    p[0] = v; p[1] = v; p[2] = v; p[3] = 255;
                }
            }
            checkerTexture = addTexture("builtin://texture/checker", "Checker", px.data(), n, n, true);
        }

        auto mat = [&](const char* name, Vec3 color, f32 metal, f32 rough, Vec3 emissive = {}, f32 ei = 0.0f, u64 tex = 0, f32 uv = 1.0f) {
            MaterialAsset m{};
            m.name = name;
            m.baseColor = color;
            m.metallic = metal;
            m.roughness = rough;
            m.emissive = emissive;
            m.emissiveIntensity = ei;
            m.baseColorTexture.id = tex;
            m.uvScale = uv;
            return addMaterial(std::string("builtin://material/") + name, m);
        };
        defaultMaterial = mat("Default", { 0.75f, 0.75f, 0.75f }, 0.0f, 0.5f);
        mat("Prototype Grid", { 1.0f, 1.0f, 1.0f }, 0.0f, 0.8f, {}, 0.0f, checkerTexture, 8.0f);
        mat("Red Plastic", { 0.80f, 0.08f, 0.06f }, 0.0f, 0.35f);
        mat("Blue Plastic", { 0.05f, 0.25f, 0.85f }, 0.0f, 0.3f);
        mat("Gold", { 1.00f, 0.78f, 0.34f }, 1.0f, 0.25f);
        mat("Copper", { 0.95f, 0.64f, 0.54f }, 1.0f, 0.4f);
        mat("Chrome", { 0.55f, 0.56f, 0.56f }, 1.0f, 0.08f);
        mat("Rough Stone", { 0.45f, 0.43f, 0.40f }, 0.0f, 0.9f);
        mat("Wood", { 0.23f, 0.135f, 0.07f }, 0.0f, 0.82f);
        mat("Emissive Orange", { 1.0f, 0.5f, 0.1f }, 0.0f, 0.5f, { 1.0f, 0.45f, 0.1f }, 20.0f);
        MaterialAsset fur{};
        fur.name         = "Fur";
        fur.baseColor    = { 0.25f, 0.14f, 0.06f };
        fur.metallic     = 0.0f;
        fur.roughness    = 0.35f;
        fur.shadingModel = ShadingModel::Hair;
        furMaterial      = addMaterial("builtin://material/Fur", fur);
    }

    // =================================================================================
    // Geometry helpers
    // =================================================================================
    void computeMorphNormals(MeshData& m)
    {
        std::unordered_map<u64, u32> at;
        std::vector<u32> weld(m.vertices.size());
        for (u32 v = 0; v < m.vertices.size(); ++v)
        {
            const Vec3& p = m.vertices[v].position;
            const auto cell = [](f32 x) { return static_cast<u64>(static_cast<i64>(std::llround(x * 50000.0f)) & 0x1FFFFF); };
            weld[v] = at.try_emplace(cell(p.x) | (cell(p.y) << 21) | (cell(p.z) << 42), static_cast<u32>(at.size())).first->second;
        }
        const usize points = at.size();
        std::vector<Vec3> moved(points), before(points), after(points);
        std::vector<u8> touched(points);
        for (MorphTarget& t : m.morphs)
        {
            std::fill(moved.begin(), moved.end(), Vec3{});
            std::fill(before.begin(), before.end(), Vec3{});
            std::fill(after.begin(), after.end(), Vec3{});
            std::fill(touched.begin(), touched.end(), u8{ 0 });
            for (const MorphTarget::Delta& d : t.deltas) { moved[weld[d.vertex]] = d.position; touched[weld[d.vertex]] = 1; }
            for (usize i = 0; i + 2 < m.indices.size(); i += 3)
            {
                const u32 v[3] = { m.indices[i], m.indices[i + 1], m.indices[i + 2] }, w[3] = { weld[v[0]], weld[v[1]], weld[v[2]] };
                if (!(touched[w[0]] | touched[w[1]] | touched[w[2]])) continue;
                const Vec3 &a = m.vertices[v[0]].position, &b = m.vertices[v[1]].position, &c = m.vertices[v[2]].position;
                const Vec3 n0 = Vec3::cross(b - a, c - a), n1 = Vec3::cross(b + moved[w[1]] - a - moved[w[0]], c + moved[w[2]] - a - moved[w[0]]);
                for (const u32 k : w) { before[k] += n0; after[k] += n1; }
            }
            // Neighbours that stay turn as well.
            t.deltas.clear();
            for (u32 v = 0; v < m.vertices.size(); ++v)
            {
                const u32 k = weld[v];
                if (after[k].lengthSq() < 1e-24f || before[k].lengthSq() < 1e-24f) continue;
                const Vec3 turn = after[k].normalized() - before[k].normalized();
                if (moved[k].lengthSq() > 1e-14f || turn.lengthSq() > 1e-6f) t.deltas.push_back({ v, moved[k], turn });
            }
        }
    }

    void computeNormals(MeshData& m)
    {
        for (Vertex& v : m.vertices) v.normal = Vec3(0.0f);
        for (usize t = 0; t + 2 < m.indices.size(); t += 3)
        {
            Vertex& a = m.vertices[m.indices[t]];
            Vertex& b = m.vertices[m.indices[t + 1]];
            Vertex& c = m.vertices[m.indices[t + 2]];
            const Vec3 n = Vec3::cross(b.position - a.position, c.position - a.position);  // area weighted
            a.normal += n; b.normal += n; c.normal += n;
        }
        for (Vertex& v : m.vertices) v.normal = v.normal.normalized();
    }

    void computeTangents(MeshData& m)
    {
        std::vector<Vec3> tan(m.vertices.size(), Vec3(0.0f)), bit(m.vertices.size(), Vec3(0.0f));
        for (usize t = 0; t + 2 < m.indices.size(); t += 3)
        {
            const u32 i0 = m.indices[t], i1 = m.indices[t + 1], i2 = m.indices[t + 2];
            const Vertex &a = m.vertices[i0], &b = m.vertices[i1], &c = m.vertices[i2];
            const Vec3 e1 = b.position - a.position, e2 = c.position - a.position;
            const f32 du1 = b.uv.x - a.uv.x, dv1 = b.uv.y - a.uv.y, du2 = c.uv.x - a.uv.x, dv2 = c.uv.y - a.uv.y;
            const f32 det = du1 * dv2 - du2 * dv1;
            if (std::fabs(det) < 1e-12f) continue;
            const f32 r = 1.0f / det;
            const Vec3 sd = (e1 * dv2 - e2 * dv1) * r;
            const Vec3 td = (e2 * du1 - e1 * du2) * r;
            for (u32 i : { i0, i1, i2 }) { tan[i] += sd; bit[i] += td; }
        }
        for (usize i = 0; i < m.vertices.size(); ++i)
        {
            Vertex& v = m.vertices[i];
            const Vec3 n = v.normal;
            Vec3 t = tan[i] - n * Vec3::dot(n, tan[i]);  // Gram-Schmidt
            if (t.lengthSq() < 1e-12f)
            {
                const Vec3 axis = std::fabs(n.y) < 0.99f ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
                t = Vec3::cross(axis, n);
            }
            t = t.normalized();
            const f32 w = Vec3::dot(Vec3::cross(n, t), bit[i]) < 0.0f ? -1.0f : 1.0f;
            v.tangent = Vec4(t, w);
        }
    }

    void fixWindingToNormals(MeshData& m)
    {
        for (usize t = 0; t + 2 < m.indices.size(); t += 3)
        {
            const Vertex &a = m.vertices[m.indices[t]], &b = m.vertices[m.indices[t + 1]], &c = m.vertices[m.indices[t + 2]];
            const Vec3 g = Vec3::cross(b.position - a.position, c.position - a.position);
            if (Vec3::dot(g, a.normal + b.normal + c.normal) < 0.0f) std::swap(m.indices[t + 1], m.indices[t + 2]);
        }
    }

    namespace primitives
    {
        namespace
        {
            MeshData finish(MeshData m)
            {
                fixWindingToNormals(m);
                computeTangents(m);
                return m;
            }
        }

        MeshData cube()
        {
            MeshData m;
            const Vec3 normals[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            for (const Vec3& n : normals)
            {
                const Vec3 up = std::fabs(n.y) > 0.5f ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                const Vec3 u = Vec3::cross(up, n), v = Vec3::cross(n, u);
                const u32 base = static_cast<u32>(m.vertices.size());
                const f32 c[4][2] = { { -1, -1 }, { -1, 1 }, { 1, 1 }, { 1, -1 } };
                for (const auto& k : c)
                {
                    Vertex vx{};
                    vx.position = (n + u * k[0] + v * k[1]) * 0.5f;
                    vx.normal   = n;
                    vx.uv       = { 0.5f - k[0] * 0.5f, 0.5f - k[1] * 0.5f };  // T26.9: u to the right of whoever looks at the face
                    m.vertices.push_back(vx);
                }
                m.indices.insert(m.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
            }
            return finish(std::move(m));
        }

        MeshData sphere(u32 slices, u32 stacks)
        {
            MeshData m;
            for (u32 y = 0; y <= stacks; ++y)
            {
                const f32 v = static_cast<f32>(y) / stacks, phi = v * kPi;
                for (u32 x = 0; x <= slices; ++x)
                {
                    const f32 u = static_cast<f32>(x) / slices, th = u * kTwoPi;
                    const Vec3 n{ std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th) };
                    Vertex vx{};
                    vx.position = n * 0.5f;
                    vx.normal   = n;
                    vx.uv       = { u, v };  // T26.9: not mirrored, seen from outside
                    m.vertices.push_back(vx);
                }
            }
            for (u32 y = 0; y < stacks; ++y)
            {
                for (u32 x = 0; x < slices; ++x)
                {
                    const u32 a = y * (slices + 1) + x, b = a + slices + 1;
                    m.indices.insert(m.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
                }
            }
            return finish(std::move(m));
        }

        MeshData sculpture(u32 n, u32 seed)
        {
            n = (std::max)(n, 2u);
            MeshData m;
            m.vertices.reserve(6ull * (n + 1) * (n + 1));
            m.indices.reserve(36ull * n * n);
            // Layered sines of the direction: lumps, ridges and fine grain, the same value for the same input,
            // so the duplicated edge vertices of neighbouring faces land on identical positions.
            const f32 o = static_cast<f32>(seed);
            auto surface = [o](const Vec3& d) {
                f32 r = 1.0f;
                r += 0.10f * std::sin(3.1f * d.x + 1.3f + 1.7f * o) * std::sin(2.7f * d.y + 0.4f) * std::sin(3.3f * d.z + 2.1f);
                r += 0.05f * std::sin(7.3f * d.x + 2.0f * d.z + 2.3f * o) * std::cos(6.1f * d.y - 1.1f);
                r += 0.02f * std::sin(17.0f * d.y + 3.0f * d.x + 0.9f * o) * std::sin(19.0f * d.z + 0.7f);
                r += 0.006f * std::sin(53.0f * d.x + 41.0f * d.y) * std::sin(47.0f * d.z - 29.0f * d.y);
                const Vec3 p = d * (0.5f * r);
                return Vec3(p.x, p.y * 1.6f, p.z);
            };
            for (u32 face = 0; face < 6; ++face)
            {
                const u32 axis = face / 2;
                const f32 sign = (face & 1) ? -1.0f : 1.0f;
                const u32 base = static_cast<u32>(m.vertices.size());
                for (u32 j = 0; j <= n; ++j)
                {
                    for (u32 i = 0; i <= n; ++i)
                    {
                        const f32 s = -1.0f + 2.0f * static_cast<f32>(i) / static_cast<f32>(n);
                        const f32 t = -1.0f + 2.0f * static_cast<f32>(j) / static_cast<f32>(n);
                        f32 c[3];
                        c[axis] = sign;
                        c[(axis + 1) % 3] = s;
                        c[(axis + 2) % 3] = t;
                        const Vec3 d = Vec3(c[0], c[1], c[2]).normalized();
                        Vertex vx{};
                        vx.position = surface(d);
                        vx.normal   = d;
                        vx.uv       = { 0.5f + 0.5f * s, 0.5f + 0.5f * t };
                        m.vertices.push_back(vx);
                    }
                }
                for (u32 j = 0; j < n; ++j)
                {
                    for (u32 i = 0; i < n; ++i)
                    {
                        const u32 a = base + j * (n + 1) + i, b = a + n + 1;
                        m.indices.insert(m.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
                    }
                }
            }
            fixWindingToNormals(m);
            computeNormals(m);
            // Smooth across the seams: average the normals of vertices at the same position.
            std::unordered_map<u64, Vec3> sum;
            sum.reserve(m.vertices.size());
            auto key = [](const Vec3& p) {
                const u64 x = std::bit_cast<u32>(p.x + 0.0f), y = std::bit_cast<u32>(p.y + 0.0f), z = std::bit_cast<u32>(p.z + 0.0f);
                return (x * 0x9E3779B97F4A7C15ull) ^ (y * 0xBF58476D1CE4E5B9ull) ^ (z * 0x94D049BB133111EBull);
            };
            for (const Vertex& v : m.vertices) sum[key(v.position)] += v.normal;
            for (Vertex& v : m.vertices) v.normal = sum[key(v.position)].normalized();
            computeTangents(m);
            return m;
        }

        MeshData plane(u32 n)
        {
            MeshData m;
            n = (std::max)(n, 1u);
            for (u32 y = 0; y <= n; ++y)
            {
                for (u32 x = 0; x <= n; ++x)
                {
                    Vertex vx{};
                    const f32 u = static_cast<f32>(x) / n, v = static_cast<f32>(y) / n;
                    vx.position = { u - 0.5f, 0.0f, 0.5f - v };
                    vx.normal   = { 0, 1, 0 };
                    vx.uv       = { u, v };
                    m.vertices.push_back(vx);
                }
            }
            for (u32 y = 0; y < n; ++y)
            {
                for (u32 x = 0; x < n; ++x)
                {
                    const u32 a = y * (n + 1) + x, b = a + n + 1;
                    m.indices.insert(m.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
                }
            }
            return finish(std::move(m));
        }

        namespace
        {
            void cap(MeshData& m, f32 y, f32 radius, u32 slices, bool up)
            {
                const u32 center = static_cast<u32>(m.vertices.size());
                Vertex c{};
                c.position = { 0, y, 0 };
                c.normal   = { 0, up ? 1.0f : -1.0f, 0 };
                c.uv       = { 0.5f, 0.5f };
                m.vertices.push_back(c);
                for (u32 i = 0; i <= slices; ++i)
                {
                    const f32 a = static_cast<f32>(i) / slices * kTwoPi;
                    Vertex v{};
                    v.position = { std::cos(a) * radius, y, std::sin(a) * radius };
                    v.normal   = c.normal;
                    v.uv       = { std::cos(a) * 0.5f + 0.5f, std::sin(a) * 0.5f + 0.5f };
                    m.vertices.push_back(v);
                }
                for (u32 i = 0; i < slices; ++i) m.indices.insert(m.indices.end(), { center, center + 1 + i, center + 2 + i });
            }
        }

        MeshData cylinder(u32 slices)
        {
            MeshData m;
            for (u32 i = 0; i <= slices; ++i)
            {
                const f32 u = static_cast<f32>(i) / slices, a = u * kTwoPi;
                const Vec3 n{ std::cos(a), 0, std::sin(a) };
                for (u32 k = 0; k < 2; ++k)
                {
                    Vertex v{};
                    v.position = { n.x * 0.5f, k ? 0.5f : -0.5f, n.z * 0.5f };
                    v.normal   = n;
                    v.uv       = { u, k ? 0.0f : 1.0f };
                    m.vertices.push_back(v);
                }
            }
            for (u32 i = 0; i < slices; ++i)
            {
                const u32 a = i * 2;
                m.indices.insert(m.indices.end(), { a, a + 1, a + 2, a + 2, a + 1, a + 3 });
            }
            cap(m, 0.5f, 0.5f, slices, true);
            cap(m, -0.5f, 0.5f, slices, false);
            return finish(std::move(m));
        }

        MeshData cone(u32 slices)
        {
            MeshData m;
            const f32 slope = 0.5f / 1.0f;  // radius / height
            for (u32 i = 0; i <= slices; ++i)
            {
                const f32 u = static_cast<f32>(i) / slices, a = u * kTwoPi;
                const Vec3 n = Vec3(std::cos(a), slope, std::sin(a)).normalized();
                Vertex base{};
                base.position = { std::cos(a) * 0.5f, -0.5f, std::sin(a) * 0.5f };
                base.normal   = n;
                base.uv       = { u, 1.0f };
                Vertex tip = base;
                tip.position = { 0, 0.5f, 0 };
                tip.uv       = { u, 0.0f };
                m.vertices.push_back(base);
                m.vertices.push_back(tip);
            }
            for (u32 i = 0; i < slices; ++i)
            {
                const u32 a = i * 2;
                m.indices.insert(m.indices.end(), { a, a + 1, a + 2 });
            }
            cap(m, -0.5f, 0.5f, slices, false);
            return finish(std::move(m));
        }

        MeshData torus(f32 major, f32 minor, u32 rings, u32 sides)
        {
            MeshData m;
            for (u32 i = 0; i <= rings; ++i)
            {
                const f32 u = static_cast<f32>(i) / rings, a = u * kTwoPi;
                for (u32 j = 0; j <= sides; ++j)
                {
                    const f32 v = static_cast<f32>(j) / sides, b = v * kTwoPi;
                    const Vec3 n{ std::cos(b) * std::cos(a), std::sin(b), std::cos(b) * std::sin(a) };
                    Vertex vx{};
                    vx.position = { (major + minor * std::cos(b)) * std::cos(a), minor * std::sin(b), (major + minor * std::cos(b)) * std::sin(a) };
                    vx.normal   = n;
                    vx.uv       = { u * 4.0f, v };
                    m.vertices.push_back(vx);
                }
            }
            for (u32 i = 0; i < rings; ++i)
            {
                for (u32 j = 0; j < sides; ++j)
                {
                    const u32 a = i * (sides + 1) + j, b = a + sides + 1;
                    m.indices.insert(m.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
                }
            }
            return finish(std::move(m));
        }
    }
}

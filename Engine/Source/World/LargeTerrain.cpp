#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/TerrainGenerator.h>
#include <Acheron/Content/ImpostorAsset.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        // False: a picture is missing.
        bool readMaps(TerrainSettings& s, const LargeTerrainComponent& tc, const std::string& root)
        {
            if (tc.heightmap.empty()) return true;
            s.heightmap = root + tc.heightmap;
            if (!tc.layerMap.empty()) s.layerMap = root + tc.layerMap;
            std::vector<u8> bytes;
            for (const std::string& f : { s.heightmap, s.layerMap })
            {
                if (f.empty()) continue;
                if (!readWholeFile(f, bytes)) return false;
                s.mapHash = hashBytes(bytes.data(), bytes.size(), s.mapHash);
            }
            return true;
        }

        std::filesystem::path shippedWorld(u64 uuid) { return std::filesystem::path("Terrain") / std::format("world_{:016x}.achterrain", uuid); }

        TerrainSettings settingsOf(const LargeTerrainComponent& tc)
        {
            TerrainSettings s;
            s.tilesPerSide = 16u << std::clamp(static_cast<i32>(tc.size), 0, 3);
            s.seed         = tc.seed;
            s.maxHeight    = std::clamp(tc.maxHeight, 10.0f, 4000.0f);
            s.featureSize  = std::clamp(tc.featureSize, 200.0f, 20000.0f);
            s.erosion      = std::clamp(tc.erosion, 0.0f, 3.0f);
            s.detail       = std::clamp(tc.detail, 0.0f, 3.0f);
            s.snowLine     = std::clamp(tc.snowLine, 1.0f, 10000.0f);
            return s;
        }

        // A packaged game carries the tiles in Terrain\ beside the executable (the working directory).
        std::filesystem::path findTiles(u64 key)
        {
            const std::filesystem::path cached = terrainCacheFile(key), shipped = std::filesystem::path("Terrain") / cached.filename();
            std::error_code ec;
            return std::filesystem::exists(shipped, ec) ? shipped : cached;
        }

        std::filesystem::path editsPath(const Scene& scene, ecs::EntityId e, const std::filesystem::path& scenePath)
        {
            std::filesystem::path p = scenePath;
            p.replace_extension();
            p += std::format("_{:016x}.achterrain", scene.uuid(e));
            return p;
        }

        std::filesystem::path shippedEdits(u64 uuid) { return std::filesystem::path("Terrain") / std::format("edits_{:016x}.achterrain", uuid); }

        f32 noise(f32 x, f32 z)
        {
            const auto h = [](i32 a, i32 b) {
                u32 v = static_cast<u32>(a) * 374761393u + static_cast<u32>(b) * 668265263u;
                v = (v ^ (v >> 13)) * 1274126177u;
                return static_cast<f32>((v ^ (v >> 16)) & 0xFFFFu) / 32767.5f - 1.0f;
            };
            const i32 ix = static_cast<i32>(std::floor(x)), iz = static_cast<i32>(std::floor(z));
            f32 fx = x - static_cast<f32>(ix), fz = z - static_cast<f32>(iz);
            fx = fx * fx * (3.0f - 2.0f * fx);
            fz = fz * fz * (3.0f - 2.0f * fz);
            const f32 a = h(ix, iz) + (h(ix + 1, iz) - h(ix, iz)) * fx, b = h(ix, iz + 1) + (h(ix + 1, iz + 1) - h(ix, iz + 1)) * fx;
            return a + (b - a) * fz;
        }
    }

    f32 largeTerrainExtent(const LargeTerrainComponent& tc)
    {
        return tc.store ? tc.store->worldSize() : static_cast<f32>(2048u << std::clamp(static_cast<i32>(tc.size), 0, 3));
    }

    DVec3 largeTerrainCorner(const LargeTerrainComponent& tc, const TransformComponent& t)
    {
        const f64 half = 0.5 * static_cast<f64>(largeTerrainExtent(tc));
        return { t.worldPosition.x - half, t.worldPosition.y, t.worldPosition.z - half };
    }

    void updateLargeTerrains(Scene& scene, AssetDatabase& assets, gfx::GfxDevice& device, f64 budgetMs)
    {
        scene.registry().each<LargeTerrainComponent>([&](ecs::EntityId e, LargeTerrainComponent& tc) {
            const auto open = [&](std::shared_ptr<TerrainStore> store) {
                tc.store = std::move(store);
                if (tc.editsLoaded) return;  // made again: the old strokes belong to the old ground
                tc.editsLoaded = true;
                std::filesystem::path file = tc.editsFile;
                if (file.empty()) file = shippedEdits(scene.uuid(e));  // a packaged game
                std::string error;
                if (!tc.store->loadEdits(file, error)) ACH_LOG_ERROR("Terrain", "The sculpted tiles in '{}' are not used: {}. The file is kept until the scene is saved with new ones.", file.string(), error);
                else if (tc.store->editedTiles()) ACH_LOG_INFO("Terrain", "{} sculpted tiles from '{}'", tc.store->editedTiles(), file.string());
            };
            const std::string matPath = std::format("project://materials/LargeTerrain_{:016x}", scene.uuid(e));
            if (!tc.terrainMaterialId || !assets.material(tc.terrainMaterialId))
            {
                tc.terrainMaterialId = AssetDatabase::idFromPath(matPath);
                if (!assets.material(tc.terrainMaterialId))
                {
                    MaterialAsset ma{};
                    ma.name      = "Large Terrain";
                    ma.baseColor = { 1.0f, 1.0f, 1.0f };
                    ma.metallic  = 0.0f;
                    ma.flags     = 1u;  // terrain layers
                    tc.terrainMaterialId = assets.addMaterial(matPath, std::move(ma));
                }
            }
            if (MaterialAsset* ma = assets.material(tc.terrainMaterialId)) ma->roughness = tc.roughness;

            if (tc.generate) { tc.generate = false; tc.failed = false; tc.generator.reset(); }
            else if ((tc.store || tc.failed) && !tc.generator) return;
            if (!tc.generator)
            {
                TerrainSettings s = settingsOf(tc);
                if (!readMaps(s, tc, assets.contentRoot()))
                {
                    if (auto store = TerrainStore::open(shippedWorld(scene.uuid(e)), 0)) { open(std::move(store)); return; }  // a packaged game
                    ACH_LOG_ERROR("Terrain", "The height map '{}' or its layer map is missing.", s.heightmap);
                    tc.failed = true;
                    return;
                }
                if (auto store = TerrainStore::open(findTiles(s.key()), s.key()))
                {
                    ACH_LOG_INFO("Terrain", "{} km of terrain, {} levels, {:.0f} MB: '{}'", s.tilesPerSide / 8, store->levels(), static_cast<f64>(store->fileBytes()) / 1048576.0, store->file().string());
                    open(std::move(store));
                    return;
                }
                ACH_LOG_INFO("Terrain", "Generating {} km of terrain", s.tilesPerSide / 8);
                tc.generator = std::make_shared<TerrainGenerator>(device, s, terrainCacheFile(s.key()));
            }
            while (!tc.generator->step(budgetMs < 0.0 ? 1000.0 : budgetMs))
                if (budgetMs >= 0.0) return;
            TerrainSettings s = settingsOf(tc);
            (void)readMaps(s, tc, assets.contentRoot());
            if (!tc.generator->error().empty())
            {
                ACH_LOG_ERROR("Terrain", "The terrain could not be generated: {}", tc.generator->error());
                tc.failed = true;
            }
            else if (auto store = TerrainStore::open(terrainCacheFile(s.key()), s.key()))  open(std::move(store));
            else tc.generate = true;  // the settings changed while it ran
            tc.generator.reset();
        });
    }

    bool sampleLargeTerrain(const LargeTerrainComponent& tc, const TransformComponent& t, f64 wx, f64 wz, f32& height, Vec3& normal)
    {
        if (!tc.store) return false;
        const DVec3 c = largeTerrainCorner(tc, t);
        const f64 x = wx - c.x, z = wz - c.z, size = tc.store->worldSize();
        if (x < 0.0 || z < 0.0 || x > size || z > size) return false;
        height = static_cast<f32>(c.y) + tc.store->height(x, z);
        constexpr f64 d = kTerrainSpacing;
        normal = Vec3(tc.store->height(x - d, z) - tc.store->height(x + d, z), 2.0f * kTerrainSpacing, tc.store->height(x, z - d) - tc.store->height(x, z + d)).normalized();
        return true;
    }

    bool raycastLargeTerrain(const LargeTerrainComponent& tc, const TransformComponent& t, const DVec3& origin, const Vec3& dir, f32 maxDistance, f32& distance, bool closed)
    {
        if (!tc.store) return false;
        const DVec3 c = largeTerrainCorner(tc, t);
        const f64 o[3] = { origin.x - c.x, origin.y - c.y, origin.z - c.z };
        const f32 d[3] = { dir.x, dir.y, dir.z };
        return tc.store->raycast(o, d, maxDistance, distance, closed);
    }

    void waterCurve(Scene& scene, ecs::EntityId e, DVec3 origin, std::vector<Vec4>& knots, std::vector<Vec4>& points, std::vector<float>* flight)
    {
        points.clear();
        if (flight) flight->clear();
        knots.clear();
        if (auto* lake = scene.registry().tryGet<LakeComponent>(e))
        {
            auto p = (scene.transform(e).worldPosition-origin).toFloat();
            points.emplace_back(p.x,p.y+lake->level,p.z,std::clamp(lake->radius,2.f,500.f));
            return;
        }
        const auto& river = scene.registry().get<RiverComponent>(e);
        for (auto child : scene.childrenOf(e))
        {
            auto& t = scene.transform(child);
            auto p = (t.worldPosition-origin).toFloat();
            knots.emplace_back(p.x,p.y,p.z,std::clamp(0.5f*t.scale.x*river.width,0.5f,100.f));
        }
        // Catmull-Rom in plan, monotone linear drop and width between controls.
        for (usize j=1; j<knots.size(); ++j)
        {
            const auto a=knots[j>1 ? j-2 : 0], b=knots[j-1], c=knots[j], d=knots[std::min(j+1,knots.size()-1)];
            int count=std::clamp(int(std::ceil(std::hypot(c.x-b.x,c.z-b.z)*2)),2,2048);
            const bool fall=b.y-c.y>1 && b.y-c.y>0.6f*std::hypot(c.x-b.x,c.z-b.z);
            if (fall && flight) count=std::max(count,24);
            for (int k=j==1 ? 0 : 1; k<=count; ++k)
            {
                float u=float(k)/float(count);
                auto cubic=[u](float w,float x,float y,float z) {
                    return x+0.5f*u*(y-w+u*(2*w-5*x+4*y-z+u*(3*(x-y)+z-w)));
                };
                // The bed descends linearly. Only the free surface follows the projectile.
                Vec4 p{fall ? std::lerp(b.x,c.x,u) : cubic(a.x,b.x,c.x,d.x),
                       std::lerp(b.y,c.y,fall && flight ? u*u : u),
                       fall ? std::lerp(b.z,c.z,u) : cubic(a.z,b.z,c.z,d.z),std::lerp(b.w,c.w,u)};
                if (flight)
                {
                    float t=fall ? u : 0.f;
                    if (!fall && !flight->empty() && flight->back()>=1)
                        t=std::min(5.f,flight->back()+std::hypot(p.x-points.back().x,p.z-points.back().z));
                    flight->push_back(t);
                }
                points.push_back(p);
            }
        }
    }

    void carveWater(Scene& scene, ecs::EntityId e, ecs::EntityId joinLake)
    {
        auto& reg=scene.registry();
        auto* lake=reg.tryGet<LakeComponent>(e);
        float depth=lake ? lake->depth : reg.get<RiverComponent>(e).depth;
        reg.each<LargeTerrainComponent,TransformComponent>([&](ecs::EntityId,LargeTerrainComponent& tc,TransformComponent& t) {
            if (!tc.store) return;
            std::vector<Vec4> knots, path;
            waterCurve(scene,e,largeTerrainCorner(tc,t),knots,path);
            if (path.empty()) return;
            const auto* pool=reg.tryGet<LakeComponent>(joinLake);
            Vec3 center{};
            if (pool) center=(scene.transform(joinLake).worldPosition-largeTerrainCorner(tc,t)).toFloat();
            // Keep the nearest channel sample, then write once per tile region.
            struct Bed { float distance{2}, level{}; };
            constexpr int side=64;
            std::unordered_map<u64,std::array<Bed,side*side>> blocks;
            for (usize k=0;k<path.size();++k)
            {
                const auto p=path[k];
                const auto a=path[k ? k-1 : k], end=path[std::min(path.size()-1,k+1)];
                const float dx=end.x-a.x,dz=end.z-a.z;
                const float grade=(end.y-a.y)/std::max(0.0001f,dx*dx+dz*dz);
                const float r=p.w/kTerrainSpacing, x=p.x/kTerrainSpacing, z=p.z/kTerrainSpacing;
                const int limit=int(largeTerrainExtent(tc)/kTerrainSpacing);
                for (int j=std::max(0,int(z-1.6f*r)); j<=std::min(limit,int(z+1.6f*r)); ++j)
                for (int i=std::max(0,int(x-1.6f*r)); i<=std::min(limit,int(x+1.6f*r)); ++i)
                {
                    float d=std::hypot(float(i)-x,float(j)-z)/r;
                    if (d>=1.6f) continue;
                    auto& b=blocks[(u64(i/side)<<32)|u32(j/side)][(j%side)*side+i%side];
                    if (d<b.distance)
                    {
                        const float projection=((float(i)-x)*dx+(float(j)-z)*dz)*kTerrainSpacing;
                        b={d,p.y+std::clamp(grade*projection,-0.28f,0.28f)};
                    }
                }
            }
            auto smooth=[](float x){ x=std::clamp(x,0.f,1.f); return x*x*(3-2*x); };
            for (auto& [key,block] : blocks)
            {
                int x=int(key>>32)*side,z=int(u32(key))*side;
                tc.store->editHeights(x,z,x+side-1,z+side-1,[&](i32 bx,i32 bz,u32 w,u32 h,std::vector<i32>& v) {
                    for (u32 j=0;j<h;++j)
                    for (u32 i=0;i<w;++i)
                    {
                        const Bed b=block[(bz+int(j)-z)*side+bx+int(i)-x];
                        if (b.distance>=1.6f) continue;
                        const float target=b.level+std::lerp(-depth,0.5f,smooth((b.distance-0.42f)/0.58f));
                        auto& value=v[j*w+i];
                        int next=int(std::round(std::lerp(target/kTerrainHeightStep,float(value),smooth((b.distance-1)/0.6f))));
                        // The demo inlet must not rebuild a bank across the existing pool.
                        if (pool && std::hypot(float(bx+int(i))*kTerrainSpacing-center.x,
                                               float(bz+int(j))*kTerrainSpacing-center.z)<pool->radius)
                            next=std::min(next,value);
                        value=next;
                    }
                });
            }
        });
    }

    void cutLargeTerrain(LargeTerrainComponent& tc, const TransformComponent& t, const DVec3& center, f32 radius, bool open)
    {
        if (!tc.store || !(radius > 0.0f)) return;
        const DVec3 c = largeTerrainCorner(tc, t);
        const f64 x = center.x - c.x, z = center.z - c.z, reach = radius + 127.0 * kTerrainHoleStep + kTerrainSpacing;
        const auto sample = [](f64 v) { return static_cast<i32>(std::lround(v / kTerrainSpacing)); };
        tc.store->editHoles(sample(x - reach), sample(z - reach), sample(x + reach), sample(z + reach), [&](i32 x0, i32 z0, u32 w, u32 h, std::vector<i8>& v) {
            for (u32 j = 0; j < h; ++j)
                for (u32 i = 0; i < w; ++i)
                {
                    const f64 inside = radius - std::hypot((x0 + static_cast<i32>(i)) * static_cast<f64>(kTerrainSpacing) - x, (z0 + static_cast<i32>(j)) * static_cast<f64>(kTerrainSpacing) - z);
                    const i8 s = static_cast<i8>(std::clamp(std::round(inside / kTerrainHoleStep), -127.0, 127.0));
                    i8& o = v[usize{ j } * w + i];
                    o = open ? (std::max)(o, s) : (std::min)(o, static_cast<i8>(-s));
                }
        });
    }

    void applyLargeTerrainBrush(LargeTerrainComponent& tc, const TransformComponent& t, const DVec3& hit, f32 dt)
    {
        if (!tc.store) return;
        if (tc.brushMode == TerrainBrushMode::Hole || tc.brushMode == TerrainBrushMode::FillHole)
        {
            cutLargeTerrain(tc, t, hit, std::clamp(tc.brushRadius, 1.0f, 150.0f), tc.brushMode == TerrainBrushMode::Hole);
            return;
        }
        const DVec3 c = largeTerrainCorner(tc, t);
        const f32 r = std::clamp(tc.brushRadius, 1.0f, 150.0f), amount = tc.brushStrength * dt;
        const bool paint = tc.brushMode >= TerrainBrushMode::PaintGrass;
        const f32 spacing = paint ? 2.0f * kTerrainSpacing : kTerrainSpacing;
        const f64 hx = (hit.x - c.x) / spacing, hz = (hit.z - c.z) / spacing;
        const f32 rs = r / spacing;
        const i32 x0 = static_cast<i32>(std::floor(hx - rs)), z0 = static_cast<i32>(std::floor(hz - rs)), x1 = static_cast<i32>(std::ceil(hx + rs)), z1 = static_cast<i32>(std::ceil(hz + rs));
        const auto weight = [&](i32 x, i32 z) {
            const f32 dx = static_cast<f32>(x - hx), dz = static_cast<f32>(z - hz);
            const f32 f = 1.0f - std::sqrt(dx * dx + dz * dz) / rs;
            return f <= 0.0f ? 0.0f : f * f * (3.0f - 2.0f * f);
        };
        if (paint)
        {
            const u32 channel = (static_cast<u32>(tc.brushMode) - static_cast<u32>(TerrainBrushMode::PaintGrass)) & 3u;
            tc.store->editSplat(x0, z0, x1, z1, [&](i32 bx, i32 bz, u32 w, u32 h, std::vector<u32>& v) {
                for (u32 j = 0; j < h; ++j)
                    for (u32 i = 0; i < w; ++i)
                    {
                        const f32 k = weight(bx + static_cast<i32>(i), bz + static_cast<i32>(j));
                        if (k <= 0.0f) continue;
                        u32& s = v[usize{ j } * w + i];
                        // Moves at least one step per call, so soft and short strokes still paint.
                        const u32 own = (s >> (channel * 8)) & 255u;
                        const u32 next = (std::min)(255u, own + (std::max)(1u, static_cast<u32>(static_cast<f32>(255u - own) * std::clamp(k * amount * 0.5f, 0.0f, 1.0f) + 0.5f)));
                        if (own == 255u) continue;
                        const f32 rest = static_cast<f32>(255u - next) / static_cast<f32>(255u - own);
                        u32 out[4], sum = next, top = channel;
                        for (u32 ch = 0; ch < 4; ++ch)
                        {
                            out[ch] = ch == channel ? next : static_cast<u32>(static_cast<f32>((s >> (ch * 8)) & 255u) * rest);
                            if (ch != channel) { sum += out[ch]; if (top == channel || out[ch] > out[top]) top = ch; }
                        }
                        out[next == 255u ? channel : top] += 255u - sum;  // the weights keep adding up to 255
                        s = out[0] | (out[1] << 8) | (out[2] << 16) | (out[3] << 24);
                    }
            });
            return;
        }
        const f32 toSteps = 1.0f / kTerrainHeightStep;
        const f32 target = static_cast<f32>(hit.y - c.y) * toSteps;
        tc.store->editHeights(x0 - 1, z0 - 1, x1 + 1, z1 + 1, [&](i32 bx, i32 bz, u32 w, u32 h, std::vector<i32>& v) {
            const std::vector<i32> old = tc.brushMode == TerrainBrushMode::Smooth ? v : std::vector<i32>();
            for (u32 j = 0; j < h; ++j)
                for (u32 i = 0; i < w; ++i)
                {
                    const i32 gx = bx + static_cast<i32>(i), gz = bz + static_cast<i32>(j);
                    const f32 k = weight(gx, gz);
                    if (k <= 0.0f) continue;
                    i32& s = v[usize{ j } * w + i];
                    const f32 blend = std::clamp(k * amount, 0.0f, 1.0f);
                    f32 delta = 0.0f;
                    switch (tc.brushMode)
                    {
                        case TerrainBrushMode::Raise:   delta = k * amount * toSteps; break;
                        case TerrainBrushMode::Lower:   delta = -k * amount * toSteps; break;
                        case TerrainBrushMode::Flatten: delta = (target - static_cast<f32>(s)) * blend; break;
                        case TerrainBrushMode::Noise:   delta = noise(static_cast<f32>(gx) * 0.1f, static_cast<f32>(gz) * 0.1f) * k * amount * toSteps; break;
                        case TerrainBrushMode::Smooth:
                        {
                            f32 sum = 0.0f;
                            u32 n = 0;
                            for (i32 dz = -2; dz <= 2; ++dz)
                                for (i32 dx = -2; dx <= 2; ++dx)
                                {
                                    const i32 x = static_cast<i32>(i) + dx, z = static_cast<i32>(j) + dz;
                                    if (x < 0 || z < 0 || x >= static_cast<i32>(w) || z >= static_cast<i32>(h)) continue;
                                    sum += static_cast<f32>(old[static_cast<usize>(z) * w + static_cast<usize>(x)]);
                                    ++n;
                                }
                            delta = (sum / static_cast<f32>(n) - static_cast<f32>(s)) * blend;
                            break;
                        }
                        default: break;
                    }
                    s += static_cast<i32>(std::lround(delta));
                }
        });
    }

    void saveTerrainEdits(Scene& scene, const std::filesystem::path& scenePath)
    {
        scene.registry().each<LargeTerrainComponent>([&](ecs::EntityId e, LargeTerrainComponent& tc) {
            if (!tc.store || tc.store->editedTiles() == 0) return;
            const std::filesystem::path file = editsPath(scene, e, scenePath);
            std::error_code ec;
            if (!tc.store->unsavedEdits() && std::filesystem::exists(file, ec)) return;
            std::string error;
            if (tc.store->saveEdits(file, error)) ACH_LOG_INFO("Terrain", "{} sculpted tiles saved to '{}'", tc.store->editedTiles(), file.string());
            else ACH_LOG_ERROR("Terrain", "The sculpted terrain was not saved to '{}': {}", file.string(), error);
        });
    }

    void loadTerrainEdits(Scene& scene, const std::filesystem::path& scenePath)
    {
        scene.registry().each<LargeTerrainComponent>([&](ecs::EntityId e, LargeTerrainComponent& tc) { tc.editsFile = editsPath(scene, e, scenePath).string(); });
    }

    u64 packageTerrains(const Scene& scene, const std::filesystem::path& outDir, std::string& error)
    {
        u64 bytes = 0;
        scene.registry().each<LargeTerrainComponent>([&](ecs::EntityId e, const LargeTerrainComponent& tc) {
            const std::filesystem::path from = tc.store ? tc.store->file() : findTiles(settingsOf(tc).key()), dir = outDir / "Terrain";
            const std::filesystem::path to = tc.heightmap.empty() ? dir / from.filename() : outDir / shippedWorld(scene.uuid(e));
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) { error = std::format("Failed to copy the terrain '{}': {}", from.string(), ec.message()); return; }
            bytes += std::filesystem::file_size(from, ec);
            const std::filesystem::path edits = outDir / shippedEdits(scene.uuid(e));
            std::filesystem::remove(edits, ec);
            if (tc.store && tc.store->editedTiles() && tc.store->saveEdits(edits, error, true)) bytes += std::filesystem::file_size(edits, ec);
        });
        return bytes;
    }

    TerrainStores openTerrainStores(const Scene& scene)
    {
        TerrainStores out;
        scene.registry().each<LargeTerrainComponent>([&](ecs::EntityId e, const LargeTerrainComponent& tc) { if (tc.store) out.emplace_back(scene.uuid(e), tc.store); });
        return out;
    }

    void giveTerrainStores(Scene& scene, const TerrainStores& stores)
    {
        scene.registry().each<LargeTerrainComponent>([&](ecs::EntityId e, LargeTerrainComponent& tc) {
            for (const auto& [uuid, store] : stores)
                if (uuid == scene.uuid(e)) { tc.store = store; tc.editsLoaded = true; }
        });
    }
}

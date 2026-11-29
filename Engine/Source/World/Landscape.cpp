#include <Acheron/World/Landscape.h>
#include <Acheron/Assets/AssetManager.h>
#include <algorithm>
#include <cmath>
#include <fstream>

namespace acheron
{
    namespace
    {
        f32 hash2D(i32 x, i32 z, u32 seed) noexcept
        {
            u32 h = static_cast<u32>(x * 374761393 + z * 668265263) ^ seed;
            h = (h ^ (h >> 13)) * 1274126177u;
            return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
        }

        f32 valueNoise2D(f32 x, f32 z, u32 seed) noexcept
        {
            const i32 ix = static_cast<i32>(std::floor(x));
            const i32 iz = static_cast<i32>(std::floor(z));
            const f32 fx = x - static_cast<f32>(ix);
            const f32 fz = z - static_cast<f32>(iz);
            const f32 ux = fx * fx * (3.0f - 2.0f * fx);
            const f32 uz = fz * fz * (3.0f - 2.0f * fz);
            const f32 a = hash2D(ix, iz, seed),     b = hash2D(ix + 1, iz, seed);
            const f32 c = hash2D(ix, iz + 1, seed), d = hash2D(ix + 1, iz + 1, seed);
            return (a + (b - a) * ux) * (1.0f - uz) + (c + (d - c) * ux) * uz;
        }

        f32 fbm2D(f32 x, f32 z, u32 seed, int octaves = 5) noexcept
        {
            f32 sum = 0.0f, amp = 0.5f, freq = 1.0f;
            for (int i = 0; i < octaves; ++i)
            {
                sum += valueNoise2D(x * freq, z * freq, seed + static_cast<u32>(i * 97)) * amp;
                freq *= 2.04f;
                amp *= 0.48f;
            }
            return sum;
        }

        f32 ridged2D(f32 x, f32 z, u32 seed) noexcept
        {
            f32 sum = 0.0f, amp = 0.55f, freq = 1.0f;
            for (int i = 0; i < 4; ++i)
            {
                const f32 n = 1.0f - std::abs(valueNoise2D(x * freq, z * freq, seed + static_cast<u32>(i * 53)) * 2.0f - 1.0f);
                sum += n * n * amp;
                freq *= 2.1f;
                amp *= 0.48f;
            }
            return sum;
        }

        f32 smoothstep(f32 e0, f32 e1, f32 x) noexcept
        {
            const f32 t = std::clamp((x - e0) / (std::max)(1e-5f, e1 - e0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }
    }

    void LandscapeData::clear()
    {
        active = false;
        heights.clear();
        splats.clear();
        m_undoStack.clear();
        m_redoStack.clear();
    }

    void LandscapeData::generateCitadelValley(u32 seed)
    {
        active = true;
        gridSize = 129;
        worldWidth = 140.0f;
        worldDepth = 140.0f;
        heights.assign(static_cast<usize>(gridSize) * gridSize, 0.0f);
        splats.assign(static_cast<usize>(gridSize) * gridSize, { 1, 0, 0, 0 });

        for (u32 gz = 0; gz < gridSize; ++gz)
        {
            const f32 vz = static_cast<f32>(gz) / static_cast<f32>(gridSize - 1);
            const f32 wz = (vz - 0.5f) * worldDepth;
            for (u32 gx = 0; gx < gridSize; ++gx)
            {
                const f32 vx = static_cast<f32>(gx) / static_cast<f32>(gridSize - 1);
                const f32 wx = (vx - 0.5f) * worldWidth;
                const usize idx = static_cast<usize>(gz) * gridSize + gx;

                const f32 distCenter = std::sqrt(wx * wx + wz * wz);
                // 1. Flat Ancient Sanctuary Courtyard around origin (radius 0..13m)
                const f32 courtyardMask = 1.0f - smoothstep(10.5f, 18.5f, distCenter);

                // 2. Alpine Lake Basin tucked in the scenic East-Northeast valley
                const f32 dxLake = (wx - 24.0f) / 18.0f;
                const f32 dzLake = (wz - 14.0f) / 22.0f;
                const f32 lakeR = std::sqrt(dxLake * dxLake + dzLake * dzLake);
                const f32 lakeDip = (1.0f - smoothstep(0.35f, 1.15f, lakeR)) * 4.4f;

                // 3. Dramatic Sculpted Highland Mountain Amphitheater surrounding the valley
                const f32 ridgeNoise = ridged2D(wx * 0.022f + 1.3f, wz * 0.022f - 0.7f, seed);
                const f32 hillsNoise = fbm2D(wx * 0.032f, wz * 0.032f, seed + 404, 5);
                const f32 rimRise    = smoothstep(22.0f, 62.0f, distCenter);
                // Keep foreground south approach gently open for scenic vista
                const f32 southOpen  = (wz < -12.0f) ? (1.0f - smoothstep(-12.0f, -45.0f, wz) * 0.55f) : 1.0f;

                f32 h = (hillsNoise - 0.38f) * 5.2f + (rimRise * rimRise) * (10.5f + ridgeNoise * 16.5f) * southOpen;
                h -= lakeDip;
                h = h * (1.0f - courtyardMask); // Flatten sanctuary courtyard smoothly at y = 0

                heights[idx] = h;

                // Paint clean RGBA splat channels: R=Grass, G=Cobble/StonePath, B=CliffRock, A=Snow
                f32 wGrass = 0.85f;
                f32 wPath  = 0.0f;
                f32 wRock  = 0.0f;
                f32 wSnow  = 0.0f;

                // Ancient Sanctuary courtyard stone plaza + crossway paths
                if (distCenter < 12.5f)
                {
                    wPath = (1.0f - smoothstep(8.5f, 12.5f, distCenter)) * 0.92f;
                    wGrass = 1.0f - wPath;
                }
                // Winding pilgrim trail south-to-north
                const f32 trailX = std::sin(wz * 0.12f) * 2.2f;
                const f32 distTrail = std::abs(wx - trailX);
                if (distTrail < 2.6f && wz > -28.0f && wz < 24.0f && h > -0.6f && h < 3.5f)
                {
                    const f32 tMask = (1.0f - smoothstep(1.2f, 2.6f, distTrail)) * 0.85f;
                    wPath = (std::max)(wPath, tMask);
                    wGrass *= (1.0f - tMask * 0.8f);
                }
                if (h > 5.5f)  wRock += smoothstep(5.5f, 11.0f, h) * 0.85f;
                if (h > 10.5f) wSnow += smoothstep(10.5f, 16.5f, h) * 1.15f;

                const f32 sum = (std::max)(0.001f, wGrass + wPath + wRock + wSnow);
                splats[idx] = { wGrass / sum, wPath / sum, wRock / sum, wSnow / sum };
            }
        }
    }

    void LandscapeData::generateAlpinePeaks(u32 seed)
    {
        active = true;
        gridSize = 129;
        worldWidth = 140.0f;
        worldDepth = 140.0f;
        heights.assign(static_cast<usize>(gridSize) * gridSize, 0.0f);
        splats.assign(static_cast<usize>(gridSize) * gridSize, { 1, 0, 0, 0 });

        for (u32 gz = 0; gz < gridSize; ++gz)
        {
            const f32 wz = (static_cast<f32>(gz) / static_cast<f32>(gridSize - 1) - 0.5f) * worldDepth;
            for (u32 gx = 0; gx < gridSize; ++gx)
            {
                const f32 wx = (static_cast<f32>(gx) / static_cast<f32>(gridSize - 1) - 0.5f) * worldWidth;
                const usize idx = static_cast<usize>(gz) * gridSize + gx;
                const f32 r = std::sqrt(wx * wx + wz * wz);
                const f32 valleyFlat = 1.0f - smoothstep(6.0f, 14.0f, r);
                const f32 h = (ridged2D(wx * 0.025f, wz * 0.025f, seed) * 18.0f + fbm2D(wx * 0.04f, wz * 0.04f, seed + 19) * 4.5f - 3.0f) * (1.0f - valleyFlat);
                heights[idx] = h;
                const f32 snow = smoothstep(8.0f, 13.5f, h);
                const f32 rock = smoothstep(3.5f, 8.5f, h) * (1.0f - snow * 0.5f);
                const f32 grass = (std::max)(0.05f, 1.0f - rock - snow);
                const f32 sum = grass + rock + snow;
                splats[idx] = { grass / sum, 0.05f / sum, rock / sum, snow / sum };
            }
        }
    }

    void LandscapeData::generateFlatMeadow(f32 width, f32 depth)
    {
        active = true;
        gridSize = 129;
        worldWidth = width;
        worldDepth = depth;
        heights.assign(static_cast<usize>(gridSize) * gridSize, 0.0f);
        splats.assign(static_cast<usize>(gridSize) * gridSize, { 1.0f, 0.0f, 0.0f, 0.0f });
    }

    f32 LandscapeData::sampleHeight(f32 worldX, f32 worldZ) const noexcept
    {
        if (!active || heights.size() < static_cast<usize>(gridSize) * gridSize) return 0.0f;

        const f32 u = std::clamp((worldX / worldWidth) + 0.5f, 0.0f, 1.0f);
        const f32 v = std::clamp((worldZ / worldDepth) + 0.5f, 0.0f, 1.0f);
        const f32 fx = u * static_cast<f32>(gridSize - 1);
        const f32 fz = v * static_cast<f32>(gridSize - 1);
        const u32 x0 = (std::min)(static_cast<u32>(fx), gridSize - 2);
        const u32 z0 = (std::min)(static_cast<u32>(fz), gridSize - 2);
        const f32 tx = fx - static_cast<f32>(x0);
        const f32 tz = fz - static_cast<f32>(z0);

        const f32 h00 = heights[static_cast<usize>(z0) * gridSize + x0];
        const f32 h10 = heights[static_cast<usize>(z0) * gridSize + x0 + 1];
        const f32 h01 = heights[static_cast<usize>(z0 + 1) * gridSize + x0];
        const f32 h11 = heights[static_cast<usize>(z0 + 1) * gridSize + x0 + 1];

        const f32 hx0 = h00 + (h10 - h00) * tx;
        const f32 hx1 = h01 + (h11 - h01) * tx;
        return hx0 + (hx1 - hx0) * tz;
    }

    Vec3 LandscapeData::sampleNormal(f32 worldX, f32 worldZ) const noexcept
    {
        if (!active) return Vec3::unitY();
        const f32 step = worldWidth / static_cast<f32>(gridSize - 1);
        const f32 hL = sampleHeight(worldX - step, worldZ);
        const f32 hR = sampleHeight(worldX + step, worldZ);
        const f32 hD = sampleHeight(worldX, worldZ - step);
        const f32 hU = sampleHeight(worldX, worldZ + step);
        return Vec3{ hL - hR, 2.0f * step, hD - hU }.normalized();
    }

    bool LandscapeData::raycast(const Ray& ray, Vec3& outHitPoint) const noexcept
    {
        if (!active) return false;
        const f32 maxDist = 220.0f;
        const f32 step = 0.65f;
        f32 prevT = 0.0f;
        Vec3 prevP = ray.origin;
        f32 prevDiff = prevP.y - sampleHeight(prevP.x, prevP.z);

        for (f32 t = step; t <= maxDist; t += step)
        {
            const Vec3 p = ray.at(t);
            if (std::abs(p.x) > worldWidth * 0.52f || std::abs(p.z) > worldDepth * 0.52f)
            {
                prevT = t; prevP = p;
                continue;
            }
            const f32 diff = p.y - sampleHeight(p.x, p.z);
            if (diff <= 0.0f && prevDiff >= 0.0f)
            {
                // Bisection refinement for exact terrain hit point
                f32 lo = prevT, hi = t;
                for (int k = 0; k < 8; ++k)
                {
                    const f32 mid = 0.5f * (lo + hi);
                    const Vec3 mp = ray.at(mid);
                    if (mp.y - sampleHeight(mp.x, mp.z) > 0.0f) lo = mid;
                    else hi = mid;
                }
                const f32 hitT = 0.5f * (lo + hi);
                outHitPoint = ray.at(hitT);
                outHitPoint.y = sampleHeight(outHitPoint.x, outHitPoint.z);
                return true;
            }
            prevT = t;
            prevP = p;
            prevDiff = diff;
        }
        return false;
    }

    bool LandscapeData::applyBrush(const Vec3& hitWorldPos, const LandscapeBrushSettings& brush, f32 dt)
    {
        if (!active || heights.size() < static_cast<usize>(gridSize) * gridSize) return false;

        const f32 r = (std::max)(0.6f, brush.radius);
        const f32 r2 = r * r;
        const f32 str = brush.strength * std::clamp(dt, 0.004f, 0.05f);
        bool modified = false;

        std::vector<f32> prevHeights;
        if (brush.mode == LandscapeBrushMode::Smooth || brush.mode == LandscapeBrushMode::HydraulicErode)
            prevHeights = heights;

        for (u32 gz = 0; gz < gridSize; ++gz)
        {
            const f32 wz = (static_cast<f32>(gz) / static_cast<f32>(gridSize - 1) - 0.5f) * worldDepth;
            const f32 dz = wz - hitWorldPos.z;
            if (std::abs(dz) > r) continue;

            for (u32 gx = 0; gx < gridSize; ++gx)
            {
                const f32 wx = (static_cast<f32>(gx) / static_cast<f32>(gridSize - 1) - 0.5f) * worldWidth;
                const f32 dx = wx - hitWorldPos.x;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 > r2) continue;

                const f32 falloff = std::pow(1.0f - std::sqrt(d2) / r, (std::max)(0.25f, brush.falloff));
                const usize idx = static_cast<usize>(gz) * gridSize + gx;
                modified = true;

                switch (brush.mode)
                {
                    case LandscapeBrushMode::Raise:
                        heights[idx] += str * falloff * 1.4f;
                        break;
                    case LandscapeBrushMode::Lower:
                        heights[idx] -= str * falloff * 1.4f;
                        break;
                    case LandscapeBrushMode::Flatten:
                        heights[idx] = heights[idx] + (brush.flattenTargetY - heights[idx]) * std::clamp(str * falloff * 1.2f, 0.0f, 1.0f);
                        break;
                    case LandscapeBrushMode::NoiseErode:
                    {
                        const f32 n = (ridged2D(wx * 0.14f, wz * 0.14f, 991) - 0.35f) * 2.2f;
                        heights[idx] += n * str * falloff * 1.6f;
                        break;
                    }
                    case LandscapeBrushMode::HydraulicErode:
                    {
                        // Thermal + hydraulic slope transport: erodes steep ridges and deposits talus in gullies
                        const f32 hC = prevHeights[idx];
                        f32 maxDiff = 0.0f, sumLow = 0.0f;
                        int lowCnt = 0;
                        const int oxs[4] = { -1, 1, 0, 0 };
                        const int ozs[4] = { 0, 0, -1, 1 };
                        for (int k = 0; k < 4; ++k)
                        {
                            const i32 nx = std::clamp(static_cast<i32>(gx) + oxs[k], 0, static_cast<i32>(gridSize - 1));
                            const i32 nz = std::clamp(static_cast<i32>(gz) + ozs[k], 0, static_cast<i32>(gridSize - 1));
                            const f32 nh = prevHeights[static_cast<usize>(nz) * gridSize + static_cast<usize>(nx)];
                            const f32 diff = hC - nh;
                            if (diff > 0.12f)
                            {
                                maxDiff = (std::max)(maxDiff, diff);
                                sumLow += nh;
                                ++lowCnt;
                            }
                        }
                        if (lowCnt > 0)
                        {
                            const f32 avgLow = sumLow / static_cast<f32>(lowCnt);
                            const f32 erodeAmt = (hC - avgLow) * std::clamp(str * falloff * 0.65f, 0.0f, 0.45f);
                            heights[idx] -= erodeAmt;
                            // Expose cliff rock splat along eroded ridges
                            const f32 rockAdd = std::clamp(maxDiff * 0.25f * falloff, 0.0f, 0.35f);
                            splats[idx].z = (std::min)(1.0f, splats[idx].z + rockAdd);
                            splats[idx].x = (std::max)(0.0f, splats[idx].x - rockAdd * 0.7f);
                        }
                        break;
                    }
                    case LandscapeBrushMode::RampRoad:
                        break;
                    case LandscapeBrushMode::Smooth:
                    {
                        f32 avg = 0.0f;
                        int cnt = 0;
                        for (int oz = -1; oz <= 1; ++oz)
                        {
                            for (int ox = -1; ox <= 1; ++ox)
                            {
                                const i32 nx = std::clamp(static_cast<i32>(gx) + ox, 0, static_cast<i32>(gridSize - 1));
                                const i32 nz = std::clamp(static_cast<i32>(gz) + oz, 0, static_cast<i32>(gridSize - 1));
                                avg += prevHeights[static_cast<usize>(nz) * gridSize + static_cast<usize>(nx)];
                                ++cnt;
                            }
                        }
                        avg /= static_cast<f32>(cnt);
                        heights[idx] += (avg - heights[idx]) * std::clamp(str * falloff * 1.8f, 0.0f, 1.0f);
                        break;
                    }
                    case LandscapeBrushMode::PaintGrass:
                    case LandscapeBrushMode::PaintPath:
                    case LandscapeBrushMode::PaintRock:
                    case LandscapeBrushMode::PaintSnow:
                    {
                        Vec4 target{ 0, 0, 0, 0 };
                        if (brush.mode == LandscapeBrushMode::PaintGrass) target.x = 1.0f;
                        if (brush.mode == LandscapeBrushMode::PaintPath)  target.y = 1.0f;
                        if (brush.mode == LandscapeBrushMode::PaintRock)  target.z = 1.0f;
                        if (brush.mode == LandscapeBrushMode::PaintSnow)  target.w = 1.0f;
                        const f32 blend = std::clamp(str * falloff * 0.9f, 0.0f, 1.0f);
                        splats[idx] = {
                            splats[idx].x + (target.x - splats[idx].x) * blend,
                            splats[idx].y + (target.y - splats[idx].y) * blend,
                            splats[idx].z + (target.z - splats[idx].z) * blend,
                            splats[idx].w + (target.w - splats[idx].w) * blend
                        };
                        break;
                    }
                }
            }
        }
        return modified;
    }

    std::unique_ptr<Mesh> LandscapeData::buildMesh(const std::string& meshName) const
    {
        auto mesh = std::make_unique<Mesh>(meshName);
        if (!active || heights.size() < static_cast<usize>(gridSize) * gridSize) return mesh;

        const u32 n = gridSize;
        std::vector<Vertex> verts(static_cast<usize>(n) * n);
        std::vector<u32> indices;
        indices.reserve(static_cast<usize>(n - 1) * (n - 1) * 6);

        for (u32 gz = 0; gz < n; ++gz)
        {
            const f32 vz = static_cast<f32>(gz) / static_cast<f32>(n - 1);
            const f32 wz = (vz - 0.5f) * worldDepth;
            for (u32 gx = 0; gx < n; ++gx)
            {
                const f32 vx = static_cast<f32>(gx) / static_cast<f32>(n - 1);
                const f32 wx = (vx - 0.5f) * worldWidth;
                const usize idx = static_cast<usize>(gz) * n + gx;

                Vertex v{};
                v.position = { wx, heights[idx], wz };
                v.texCoord = { vx, vz };
                v.color    = splats[idx];
                verts[idx] = v;
            }
        }

        for (u32 gz = 0; gz + 1 < n; ++gz)
        {
            for (u32 gx = 0; gx + 1 < n; ++gx)
            {
                const u32 i00 = gz * n + gx;
                const u32 i10 = (gz + 1) * n + gx;
                const u32 i11 = i10 + 1;
                const u32 i01 = i00 + 1;
                // LH CW upward-facing (+Y normal)
                indices.push_back(i00); indices.push_back(i10); indices.push_back(i11);
                indices.push_back(i00); indices.push_back(i11); indices.push_back(i01);
            }
        }

        mesh->setGeometry(std::move(verts), std::move(indices));
        mesh->calculateNormals();
        mesh->calculateTangents();
        mesh->clearSubMeshes();
        mesh->addSubMesh(SubMesh{ meshName, 0, mesh->indexCount(), 0, "TerrainBiome", mesh->bounds() });
        return mesh;
    }

    void LandscapeData::rebuildAndUpload(AssetManager& assets, const std::string& meshName) const
    {
        if (!active) return;
        assets.registerMesh(buildMesh(meshName));
    }

    bool LandscapeData::sculptRamp(const Vec3& startPos, const Vec3& endPos, f32 halfWidth, bool paintCobble)
    {
        if (!active || heights.size() < static_cast<usize>(gridSize) * gridSize) return false;
        const Vec2 a{ startPos.x, startPos.z };
        const Vec2 b{ endPos.x, endPos.z };
        const Vec2 ab = b - a;
        const f32 lenSq = ab.x * ab.x + ab.y * ab.y;
        if (lenSq < 0.25f) return false;

        pushUndoSnapshot();
        const f32 outerW = (std::max)(1.5f, halfWidth * 1.85f);
        bool modified = false;

        for (u32 gz = 0; gz < gridSize; ++gz)
        {
            const f32 wz = (static_cast<f32>(gz) / static_cast<f32>(gridSize - 1) - 0.5f) * worldDepth;
            for (u32 gx = 0; gx < gridSize; ++gx)
            {
                const f32 wx = (static_cast<f32>(gx) / static_cast<f32>(gridSize - 1) - 0.5f) * worldWidth;
                const Vec2 p{ wx, wz };
                const f32 t = std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / lenSq, 0.0f, 1.0f);
                const Vec2 proj{ a.x + ab.x * t, a.y + ab.y * t };
                const f32 dist = std::sqrt((p.x - proj.x) * (p.x - proj.x) + (p.y - proj.y) * (p.y - proj.y));
                if (dist > outerW) continue;

                const f32 targetH = startPos.y + (endPos.y - startPos.y) * t;
                const f32 blend = 1.0f - smoothstep(halfWidth * 0.55f, outerW, dist);
                const usize idx = static_cast<usize>(gz) * gridSize + gx;
                heights[idx] = heights[idx] + (targetH - heights[idx]) * blend;
                if (paintCobble)
                {
                    const f32 pb = 1.0f - smoothstep(halfWidth * 0.45f, halfWidth * 1.15f, dist);
                    splats[idx].x *= (1.0f - pb * 0.88f);
                    splats[idx].y = (std::max)(splats[idx].y, pb * 0.94f);
                }
                modified = true;
            }
        }
        return modified;
    }

    void LandscapeData::pushUndoSnapshot()
    {
        if (!active || heights.empty()) return;
        m_undoStack.push_back(Snapshot{ heights, splats });
        if (m_undoStack.size() > kMaxTerrainUndo) m_undoStack.pop_front();
        m_redoStack.clear();
    }

    bool LandscapeData::undo()
    {
        if (m_undoStack.empty()) return false;
        m_redoStack.push_back(Snapshot{ heights, splats });
        heights = std::move(m_undoStack.back().heights);
        splats  = std::move(m_undoStack.back().splats);
        m_undoStack.pop_back();
        return true;
    }

    bool LandscapeData::redo()
    {
        if (m_redoStack.empty()) return false;
        m_undoStack.push_back(Snapshot{ heights, splats });
        heights = std::move(m_redoStack.back().heights);
        splats  = std::move(m_redoStack.back().splats);
        m_redoStack.pop_back();
        return true;
    }

    Result<void> LandscapeData::saveToFile(const std::string& filePath) const
    {
        if (!active || heights.empty()) return std::unexpected("No active landscape to save.");
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return std::unexpected("Cannot open terrain file for writing: " + filePath);

        const u32 magic = 0x54484341u; // 'ACHT'
        const u32 ver   = 1u;
        out.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
        out.write(reinterpret_cast<const char*>(&ver), sizeof(ver));
        out.write(reinterpret_cast<const char*>(&gridSize), sizeof(gridSize));
        out.write(reinterpret_cast<const char*>(&worldWidth), sizeof(worldWidth));
        out.write(reinterpret_cast<const char*>(&worldDepth), sizeof(worldDepth));
        out.write(reinterpret_cast<const char*>(heights.data()), static_cast<std::streamsize>(heights.size() * sizeof(f32)));
        out.write(reinterpret_cast<const char*>(splats.data()), static_cast<std::streamsize>(splats.size() * sizeof(Vec4)));
        return out.good() ? Result<void>{} : std::unexpected("Failed writing terrain file: " + filePath);
    }

    Result<void> LandscapeData::loadFromFile(const std::string& filePath)
    {
        std::ifstream in(filePath, std::ios::binary);
        if (!in.is_open()) return std::unexpected("Cannot open terrain file: " + filePath);

        u32 magic = 0, ver = 0, gs = 0;
        f32 ww = 0.0f, wd = 0.0f;
        in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        in.read(reinterpret_cast<char*>(&ver), sizeof(ver));
        in.read(reinterpret_cast<char*>(&gs), sizeof(gs));
        in.read(reinterpret_cast<char*>(&ww), sizeof(ww));
        in.read(reinterpret_cast<char*>(&wd), sizeof(wd));
        if (!in.good() || magic != 0x54484341u || gs < 5 || gs > 513)
            return std::unexpected("Invalid .achterrain header: " + filePath);

        const usize count = static_cast<usize>(gs) * gs;
        std::vector<f32> h(count);
        std::vector<Vec4> s(count);
        in.read(reinterpret_cast<char*>(h.data()), static_cast<std::streamsize>(count * sizeof(f32)));
        in.read(reinterpret_cast<char*>(s.data()), static_cast<std::streamsize>(count * sizeof(Vec4)));
        if (!in.good()) return std::unexpected("Truncated .achterrain payload: " + filePath);

        gridSize   = gs;
        worldWidth = ww;
        worldDepth = wd;
        heights    = std::move(h);
        splats     = std::move(s);
        active     = true;
        m_undoStack.clear();
        m_redoStack.clear();
        return {};
    }
}

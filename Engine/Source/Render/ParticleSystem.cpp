#include <Acheron/Render/ParticleSystem.h>
#include "WorldViewConstants.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/World/LargeTerrain.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

namespace acheron::render
{
    using namespace gfx;
    using namespace world;

    namespace
    {
        constexpr u32 kPartFlagLit          = 1u;
        constexpr u32 kPartFlagAdditive     = 2u;
        constexpr u32 kPartFlagFogCoupled   = 4u;
        constexpr u32 kPartFlagLitFeatureOn = 8u;
        constexpr u32 kPartFlagSpray        = 16u;
        constexpr u32 kPartFlagFeaturesOn   = 32u;
        constexpr u32 kPartFlagCollision    = 64u;
        constexpr u32 kPartFlagVortex       = 128u;
        constexpr u32 kPartFlagFlipbook     = 256u;
        constexpr u32 kPartFlagRibbonTrail  = 512u;
        constexpr u32 kPartFlagRibbonFixed  = 1024u;
        constexpr u32 kPartFlagMesh         = 2048u;
        constexpr u32 kPartFlagEmitLights   = 4096u;
        constexpr u32 kPartFlagEffect       = 8192u;

        constexpr u32 kMaxParticleGroups  = 65536u / 64u;
        constexpr u32 kMaxRibbonSamples   = 256u;
        constexpr u32 kMaxLightCandidates = 2048u;

        struct RibbonSampleGpu
        {
            Vec3 pos;
            f32  age;
            Vec3 sideVec;
            f32  arcLen;
        };
        static_assert(sizeof(RibbonSampleGpu) == 32);

        struct ParticleCB
        {
            Vec4 emitterPos;       // w = shapeRadius
            Vec4 emitterForward;   // w = spreadRad
            Vec4 gravityDrag;      // xyz = gravity, w = drag
            Vec4 colorStart;       // rgb = albedo (lit) or color * emissive, w = sizeStart
            Vec4 colorEnd;         // rgb = albedo (lit) or color * emissive, w = sizeEnd
            Vec4 simParams;        // dt, curlStrength, lifeMin, lifeMax
            Vec4 speedParams;      // speedMin, speedMax, time, sprayFlag
            u32 maxParticles, emitBudget, shape, frameSeed;
            u32 particlesUav, aliveListUav, drawArgsUav, depthSrv;
            u32 deterministic;
            u32 deadCountUav;
            u32 flags;
            u32 wetMaskSrv;
            Vec4 originShift;      // xyz = originShift, w = prewarmSeconds
            Vec4 curlOrigin;       // xyz = renderOrigin, w = emissionRate (prewarm)
            Vec4 lightParams;      // x = phaseG, y = selfShadow, z = opacity, w = fogDensity
            u32 fogVolumeSrv;
            u32 particleFogUav;
            u32 emitterIndex;
            u32 emitterBoundsUav;
            // T14.2 fields (224 B)
            Vec4 collisionParams;  // x = bounce, y = friction, z = killChance, w = thickness
            Vec4 vortexAxisStr;    // xyz = normalized axis, w = vortexStrength
            Vec4 vortexParams;     // x = pull, y = radius, z = falloff, w = curlFrequency
            Vec4 lightEmitParams;  // x = lightRange, y = lightIntensity, z = ribbonUvScale, w = spinSpeed
            Vec4 eventParams;      // x = interval, y = inheritVel, z = flipbookFps, w = flipbookMotionScale
            Vec4 prevDepthSize;    // xy = dims, zw = inv dims
            Mat4 prevInvViewProj;
            u32 prevDepthSrv;
            u32 curlTexSrv;
            u32 readEventSrv;
            u32 writeEventUav;
            u32 eventTrigger;
            u32 eventSpawnCount;
            u32 flipbookDims;
            u32 flipbookTexSrv;
            u32 flipbookMvSrv;
            u32 ribbonBufUav;
            u32 meshInfoPacked;
            u32 meshIndexCount;
            u32 meshFirstIndex;
            u32 meshBaseVertex;
            u32 lightCandUav;
            u32 lightCandCountUav;
            u32 valuesSrv;
            u32 lookBuf;
            f32 trailSeconds;
            u32 pad0;
        };
        static_assert(sizeof(ParticleCB) == 464);
        static_assert(sizeof(ParticleCB) == sizeof(ParticleFrame::JobRef::cbData));
        static_assert(sizeof(ParticleCB) == sizeof(ParticleFrame::RibbonJobRef::cbData));

        u16 floatToHalf(f32 f) noexcept
        {
            u32 x;
            std::memcpy(&x, &f, 4);
            const u32 sign = (x >> 16) & 0x8000u;
            const i32 exp  = static_cast<i32>((x >> 23) & 0xFFu) - 127;
            u32 mant = x & 0x007FFFFFu;
            if (exp <= -15) return static_cast<u16>(sign);
            if (exp >= 16)  return static_cast<u16>(sign | 0x7BFFu);
            return static_cast<u16>(sign | (static_cast<u32>(exp + 15) << 10) | (mant >> 13));
        }

        // Generates a periodic 3D divergence-free vector field F = curl_h(Psi) on a dim^3 torus.
        // Because central-difference operators commute on a periodic lattice, discrete div_h(F) == 0 everywhere.
        void generateTiledCurlNoise3D(u32 dim, std::vector<Vec3>& outField)
        {
            const usize total = static_cast<usize>(dim) * dim * dim;
            std::vector<Vec3> psi(total);
            const f32 invDim = 1.0f / static_cast<f32>(dim);

            // Multi-octave periodic vector potential on [0, 2pi)^3 (zero downloads, smooth & isotropic)
            for (u32 z = 0; z < dim; ++z)
            {
                const f32 pz = kTwoPi * (static_cast<f32>(z) * invDim);
                for (u32 y = 0; y < dim; ++y)
                {
                    const f32 py = kTwoPi * (static_cast<f32>(y) * invDim);
                    for (u32 x = 0; x < dim; ++x)
                    {
                        const f32 px = kTwoPi * (static_cast<f32>(x) * invDim);
                        Vec3 p{};
                        // Octave 1 (fundamental eddies)
                        p.x += 0.65f * std::sin(py + 0.37f) * std::cos(pz - 0.81f) + 0.45f * std::cos(px - py + 1.12f) * std::sin(pz + 0.54f);
                        p.y += 0.65f * std::sin(pz + 1.19f) * std::cos(px + 0.43f) + 0.45f * std::cos(py - pz - 0.67f) * std::sin(px - 0.91f);
                        p.z += 0.65f * std::sin(px - 0.73f) * std::cos(py + 1.05f) + 0.45f * std::cos(pz - px + 0.29f) * std::sin(py + 1.33f);
                        // Octave 2 (medium swirls)
                        p.x += 0.30f * std::sin(2.0f * py - pz + 0.9f) * std::cos(2.0f * px + 0.2f);
                        p.y += 0.30f * std::sin(2.0f * pz - px - 0.5f) * std::cos(2.0f * py + 1.4f);
                        p.z += 0.30f * std::sin(2.0f * px - py + 1.7f) * std::cos(2.0f * pz - 0.8f);
                        // Octave 3 (fine wisps)
                        p.x += 0.14f * std::cos(3.0f * pz + 2.0f * px - 0.4f) * std::sin(2.0f * py + 0.6f);
                        p.y += 0.14f * std::cos(3.0f * px + 2.0f * py + 1.1f) * std::sin(2.0f * pz - 0.3f);
                        p.z += 0.14f * std::cos(3.0f * py + 2.0f * pz - 1.2f) * std::sin(2.0f * px + 0.9f);
                        psi[(static_cast<usize>(z) * dim + y) * dim + x] = p;
                    }
                }
            }

            auto at = [&](i32 x, i32 y, i32 z) -> const Vec3& {
                const u32 wx = static_cast<u32>((x % static_cast<i32>(dim) + static_cast<i32>(dim)) % static_cast<i32>(dim));
                const u32 wy = static_cast<u32>((y % static_cast<i32>(dim) + static_cast<i32>(dim)) % static_cast<i32>(dim));
                const u32 wz = static_cast<u32>((z % static_cast<i32>(dim) + static_cast<i32>(dim)) % static_cast<i32>(dim));
                return psi[(static_cast<usize>(wz) * dim + wy) * dim + wx];
            };

            outField.resize(total);
            const f32 inv2h = 0.5f * static_cast<f32>(dim) / kTwoPi;
            f64 sumSq = 0.0;
            for (u32 z = 0; z < dim; ++z)
            {
                for (u32 y = 0; y < dim; ++y)
                {
                    for (u32 x = 0; x < dim; ++x)
                    {
                        const i32 ix = static_cast<i32>(x), iy = static_cast<i32>(y), iz = static_cast<i32>(z);
                        const Vec3 dPsiDx = (at(ix + 1, iy, iz) - at(ix - 1, iy, iz)) * inv2h;
                        const Vec3 dPsiDy = (at(ix, iy + 1, iz) - at(ix, iy - 1, iz)) * inv2h;
                        const Vec3 dPsiDz = (at(ix, iy, iz + 1) - at(ix, iy, iz - 1)) * inv2h;
                        const Vec3 curl{ dPsiDy.z - dPsiDz.y, dPsiDz.x - dPsiDx.z, dPsiDx.y - dPsiDy.x };
                        outField[(static_cast<usize>(z) * dim + y) * dim + x] = curl;
                        sumSq += static_cast<f64>(curl.lengthSq());
                    }
                }
            }
            const f32 rms = static_cast<f32>(std::sqrt(sumSq / static_cast<f64>(total)));
            const f32 scale = rms > 1e-5f ? (1.15f / rms) : 1.0f;
            for (Vec3& v : outField) v = v * scale;
        }

        // Generates a procedural 8x8 billowing smoke puff flipbook (512x512 RGBA8) plus exact
        // 2D advection motion vectors (512x512 RG8) via a lightweight 2D semi-Lagrangian fluid sim.
        void generateSmokeFlipbookAtlas(u32 grid, u32 tilePx, std::vector<u8>& rgbaOut, std::vector<u8>& mvOut)
        {
            const u32 atlasW = grid * tilePx;
            const u32 atlasH = grid * tilePx;
            rgbaOut.assign(static_cast<usize>(atlasW) * atlasH * 4, 0u);
            mvOut.assign(static_cast<usize>(atlasW) * atlasH * 2, 128u);

            const u32 N = tilePx;
            const u32 frames = grid * grid;
            std::vector<f32> dens(static_cast<usize>(N) * N, 0.0f);
            std::vector<f32> nextDens(static_cast<usize>(N) * N, 0.0f);
            std::vector<Vec2> vel(static_cast<usize>(N) * N, Vec2{});

            auto sampleBilin = [&](const std::vector<f32>& field, f32 fx, f32 fy) -> f32 {
                fx = std::clamp(fx, 0.0f, static_cast<f32>(N - 1) - 1e-3f);
                fy = std::clamp(fy, 0.0f, static_cast<f32>(N - 1) - 1e-3f);
                const u32 x0 = static_cast<u32>(fx), y0 = static_cast<u32>(fy);
                const u32 x1 = (std::min)(x0 + 1u, N - 1u), y1 = (std::min)(y0 + 1u, N - 1u);
                const f32 tx = fx - static_cast<f32>(x0), ty = fy - static_cast<f32>(y0);
                const f32 a = field[y0 * N + x0] * (1.0f - tx) + field[y0 * N + x1] * tx;
                const f32 b = field[y1 * N + x0] * (1.0f - tx) + field[y1 * N + x1] * tx;
                return a * (1.0f - ty) + b * ty;
            };

            // Seed an organic multi-lobe smoke core at frame 0
            for (u32 y = 0; y < N; ++y)
            {
                const f32 ny = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                for (u32 x = 0; x < N; ++x)
                {
                    const f32 nx = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                    const f32 r2 = nx * nx + ny * ny;
                    const f32 lobe = 0.78f + 0.22f * std::sin(nx * 5.2f + 0.4f) * std::cos(ny * 4.8f - 0.7f);
                    dens[y * N + x] = std::clamp(std::exp(-r2 * 6.5f) * lobe, 0.0f, 1.0f);
                }
            }

            constexpr f32 kMaxMvUv = 0.045f;  // normalized per-frame UV displacement ceiling encoded into [0, 255]
            for (u32 f = 0; f < frames; ++f)
            {
                const f32 t = static_cast<f32>(f) / static_cast<f32>(frames);
                const u32 cellX = f % grid;
                const u32 cellY = f / grid;

                // Evaluate 2D swirling + expanding buoyancy velocity field (in tile UV units per frame)
                for (u32 y = 0; y < N; ++y)
                {
                    const f32 ny = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                    for (u32 x = 0; x < N; ++x)
                    {
                        const f32 nx = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                        const f32 r = std::sqrt(nx * nx + ny * ny);
                        const f32 invR = 1.0f / (std::max)(r, 0.08f);

                        // Expanding radial puff + counter-rotating vortex pair + multi-frequency curl eddies
                        const f32 expRate = 0.014f * (1.0f - 0.65f * t) * std::exp(-r * r * 1.4f);
                        f32 vx = nx * invR * expRate * r;
                        f32 vy = ny * invR * expRate * r - 0.0045f * (1.0f - r * r * 0.6f);

                        // Twin smoke-ring curling eddies (left CCW, right CW)
                        const f32 dxL = nx + 0.28f, dyL = ny + 0.05f;
                        const f32 wL  = 0.015f * std::exp(-(dxL * dxL + dyL * dyL) * 4.2f);
                        vx += -dyL * wL;
                        vy +=  dxL * wL;

                        const f32 dxR = nx - 0.28f, dyR = ny - 0.04f;
                        const f32 wR  = 0.015f * std::exp(-(dxR * dxR + dyR * dyR) * 4.2f);
                        vx +=  dyR * wR;
                        vy += -dxR * wR;

                        // Fine turbulent curl perturbation
                        const f32 ph = t * 4.5f;
                        vx += 0.007f * std::cos(ny * 4.2f + ph) * std::sin(nx * 3.1f - ph * 0.7f);
                        vy += 0.007f * std::sin(nx * 4.2f - ph) * std::cos(ny * 3.1f + ph * 0.6f);

                        vel[y * N + x] = { vx, vy };
                    }
                }

                // Write frame `f` into the atlas with soft radial mask & internal billow shading
                const f32 lifeEnv = std::sin(std::clamp((t + 0.06f) / 1.06f, 0.0f, 1.0f) * kPi);
                for (u32 y = 0; y < N; ++y)
                {
                    const f32 ny = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                    const u32 ay = cellY * N + y;
                    for (u32 x = 0; x < N; ++x)
                    {
                        const f32 nx = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                        const u32 ax = cellX * N + x;
                        const f32 r2 = nx * nx + ny * ny;
                        const f32 edgeMask = std::pow(std::clamp(1.0f - r2, 0.0f, 1.0f), 1.35f);

                        const f32 d = dens[y * N + x];
                        const f32 dUp = dens[(y > 0 ? y - 1 : 0) * N + x];
                        const f32 dLt = dens[y * N + (x > 0 ? x - 1 : 0)];
                        const f32 gradShade = std::clamp(0.86f + (d - dUp) * 0.55f + (d - dLt) * 0.35f, 0.65f, 1.0f);
                        const f32 alpha = std::clamp(d * edgeMask * (0.45f + 0.75f * lifeEnv), 0.0f, 1.0f);

                        const usize p4 = (static_cast<usize>(ay) * atlasW + ax) * 4;
                        const u8 shade8 = static_cast<u8>(std::lround(gradShade * 255.0f));
                        rgbaOut[p4 + 0] = shade8;
                        rgbaOut[p4 + 1] = shade8;
                        rgbaOut[p4 + 2] = shade8;
                        rgbaOut[p4 + 3] = static_cast<u8>(std::lround(alpha * 255.0f));

                        const Vec2 v = vel[y * N + x];
                        const usize p2 = (static_cast<usize>(ay) * atlasW + ax) * 2;
                        mvOut[p2 + 0] = static_cast<u8>(std::lround(std::clamp(v.x / kMaxMvUv * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                        mvOut[p2 + 1] = static_cast<u8>(std::lround(std::clamp(v.y / kMaxMvUv * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                    }
                }

                // Semi-Lagrangian advection step to evolve density into frame f + 1
                const f32 inject = (f < 22u) ? (0.14f * (1.0f - static_cast<f32>(f) / 22.0f)) : 0.0f;
                const f32 decay  = (f < 36u) ? 0.992f : 0.968f;
                for (u32 y = 0; y < N; ++y)
                {
                    const f32 ny = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                    for (u32 x = 0; x < N; ++x)
                    {
                        const f32 nx = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(N) * 2.0f - 1.0f;
                        const Vec2 v = vel[y * N + x];
                        const f32 srcX = static_cast<f32>(x) - v.x * static_cast<f32>(N);
                        const f32 srcY = static_cast<f32>(y) - v.y * static_cast<f32>(N);
                        f32 adv = sampleBilin(dens, srcX, srcY) * decay;
                        if (inject > 0.0f)
                        {
                            const f32 r2 = nx * nx + ny * ny;
                            const f32 puffNoise = 0.75f + 0.25f * std::sin((nx + t * 2.0f) * 7.0f) * std::cos((ny - t * 1.5f) * 7.0f);
                            adv = (std::min)(1.0f, adv + inject * std::exp(-r2 * 5.5f) * puffNoise);
                        }
                        nextDens[y * N + x] = adv;
                    }
                }
                dens.swap(nextDens);
            }
        }

        // SLERP between two unit vectors for smooth sword-blade orientation arc interpolation at 30 fps.
        Vec3 slerpUnit(const Vec3& a, const Vec3& b, f32 t) noexcept
        {
            const f32 d = std::clamp(Vec3::dot(a, b), -1.0f, 1.0f);
            if (d > 0.9995f) return (a * (1.0f - t) + b * t).normalized();
            if (d < -0.9995f)
            {
                const Vec3 ortho = std::abs(a.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 };
                const Vec3 perp = Vec3::cross(a, ortho).normalized();
                return (a * std::cos(kPi * t) + perp * std::sin(kPi * t)).normalized();
            }
            const f32 theta = std::acos(d);
            const f32 sinT = std::sin(theta);
            return (a * (std::sin((1.0f - t) * theta) / sinT) + b * (std::sin(t * theta) / sinT)).normalized();
        }

        // CPU flipbook frame index + fraction math (matches SampleFlipbookMotionBlended in Particles.hlsl).
        struct FlipbookFrameInfo { u32 f0, f1; f32 frac; };
        FlipbookFrameInfo evalFlipbookFrame(u32 cols, u32 rows, f32 fps, f32 lifeT, f32 age) noexcept
        {
            const u32 total = (std::max)(cols, 1u) * (std::max)(rows, 1u);
            const f32 frameF = (fps > 0.0f)
                ? std::fmod((std::max)(age, 0.0f) * fps, static_cast<f32>(total))
                : std::clamp(lifeT, 0.0f, 1.0f) * static_cast<f32>((std::max)(total - 1u, 1u));
            const u32 f0 = (std::min)(static_cast<u32>(std::floor(frameF)), total - 1u);
            const u32 f1 = (fps > 0.0f) ? ((f0 + 1u) % total) : (std::min)(f0 + 1u, total - 1u);
            return { f0, f1, frameF - std::floor(frameF) };
        }
    }

    ParticleSystem::ParticleSystem(GfxDevice& device)
        : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        m_initPso          = pc.createCompute({ "World.ParticleInit",        { "World/Particles.hlsl", "ParticleInitCS",        "cs_6_6" } });
        m_clearArgsPso     = pc.createCompute({ "World.ParticleClearArgs",   { "World/Particles.hlsl", "ParticleClearArgsCS",   "cs_6_6" } });
        m_simPso           = pc.createCompute({ "World.ParticleSim",         { "World/Particles.hlsl", "ParticleSimCS",         "cs_6_6" } });
        m_deadCountPso     = pc.createCompute({ "World.ParticleDeadCount",   { "World/Particles.hlsl", "ParticleDeadCountCS",   "cs_6_6" } });
        m_eventClearPso    = pc.createCompute({ "World.ParticleEventClear",  { "World/Particles.hlsl", "ParticleEventClearCS",  "cs_6_6" } });
        m_lightClearPso    = pc.createCompute({ "World.ParticleLightClear",  { "World/Particles.hlsl", "ParticleLightClearCS",  "cs_6_6" } });
        m_lightGatherPso   = pc.createCompute({ "World.ParticleLightGather", { "World/Particles.hlsl", "ParticleLightGatherCS", "cs_6_6" } });
        m_lightCopyPso     = pc.createCompute({ "World.ParticleLightCopy",   { "World/Particles.hlsl", "ParticleLightCopyCS",   "cs_6_6" } });
        m_lightSelectPso   = pc.createCompute({ "World.ParticleLightSelect", { "World/Particles.hlsl", "ParticleLightSelectCS", "cs_6_6" } });
        m_fogClearPso      = pc.createCompute({ "World.ParticleFogClear",    { "World/Particles.hlsl", "ParticleFogClearCS",    "cs_6_6" } });
        m_fogSplatPso      = pc.createCompute({ "World.ParticleFogSplat",    { "World/Particles.hlsl", "ParticleFogSplatCS",    "cs_6_6" } });
        m_ribbonFogSplatPso = pc.createCompute({ "World.RibbonFogSplat",     { "World/Particles.hlsl", "RibbonFogSplatCS",      "cs_6_6" } });

        GraphicsPipelineDesc add{};
        add.name                   = "World.ParticlesAdditive";
        add.vs                     = { "World/Particles.hlsl", "ParticleVS", "vs_6_6" };
        add.ps                     = { "World/Particles.hlsl", "ParticlePS", "ps_6_6" };
        add.cullMode               = D3D12_CULL_MODE_NONE;
        add.depthTest              = true;
        add.depthWrite             = false;
        add.depthFunc              = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        add.renderTargetCount      = 2;
        add.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        add.renderTargetFormats[1] = DXGI_FORMAT_R8_UNORM;
        add.blend[0]               = BlendState::additive();
        add.blend[1]               = { true, D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_MAX,
                                       D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_MAX, D3D12_COLOR_WRITE_ENABLE_ALL };
        add.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_renderAdditive = pc.createGraphics(add);

        GraphicsPipelineDesc alpha = add;
        alpha.name     = "World.ParticlesAlpha";
        alpha.blend[0] = BlendState::premultiplied();
        m_renderAlpha  = pc.createGraphics(alpha);

        // T14.2 Ribbons & trails
        GraphicsPipelineDesc ribAdd = add;
        ribAdd.name = "World.ParticlesRibbonAdditive";
        ribAdd.vs   = { "World/Particles.hlsl", "RibbonVS", "vs_6_6" };
        ribAdd.ps   = { "World/Particles.hlsl", "RibbonPS", "ps_6_6" };
        m_ribbonAdditive = pc.createGraphics(ribAdd);

        GraphicsPipelineDesc ribAlpha = ribAdd;
        ribAlpha.name     = "World.ParticlesRibbonAlpha";
        ribAlpha.blend[0] = BlendState::premultiplied();
        m_ribbonAlpha     = pc.createGraphics(ribAlpha);

        // T14.2 Mesh particles (opaque depth-writing lit, additive energy shards, or premultiplied)
        GraphicsPipelineDesc meshOp = add;
        meshOp.name       = "World.ParticlesMeshOpaque";
        meshOp.vs         = { "World/Particles.hlsl", "MeshParticleVS", "vs_6_6" };
        meshOp.ps         = { "World/Particles.hlsl", "MeshParticlePS", "ps_6_6" };
        meshOp.cullMode   = D3D12_CULL_MODE_BACK;
        meshOp.depthWrite = true;
        meshOp.blend[0]   = BlendState::opaque();
        m_meshOpaque      = pc.createGraphics(meshOp);

        GraphicsPipelineDesc meshAdd = meshOp;
        meshAdd.name       = "World.ParticlesMeshAdditive";
        meshAdd.cullMode   = D3D12_CULL_MODE_NONE;
        meshAdd.depthWrite = false;
        meshAdd.blend[0]   = BlendState::additive();
        m_meshAdditive     = pc.createGraphics(meshAdd);

        GraphicsPipelineDesc meshAlp = meshAdd;
        meshAlp.name     = "World.ParticlesMeshAlpha";
        meshAlp.blend[0] = BlendState::premultiplied();
        m_meshAlpha      = pc.createGraphics(meshAlp);

        // T8.3 weighted blended OIT
        GraphicsPipelineDesc oitDesc = add;
        oitDesc.name                   = "World.ParticlesOit";
        oitDesc.ps                     = { "World/Particles.hlsl", "ParticleOitPS", "ps_6_6" };
        oitDesc.renderTargetCount      = 2;
        oitDesc.renderTargetFormats[1] = DXGI_FORMAT_R16_FLOAT;
        oitDesc.blend[0]               = BlendState::additive();
        oitDesc.blend[1]               = { true, D3D12_BLEND_ZERO, D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_OP_ADD,
                                           D3D12_BLEND_ZERO, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_COLOR_WRITE_ENABLE_ALL };
        m_renderOit  = pc.createGraphics(oitDesc);
        m_oitResolve = pc.createCompute({ "World.ParticleOitResolve", { "World/Particles.hlsl", "ParticleOitResolveCS", "cs_6_6" } });

        createProceduralResources();
    }

    ParticleSystem::~ParticleSystem()
    {
        for (auto& [k, e] : m_emitters)
        {
            if (e.particles.isValid()) m_device.destroy(e.particles);
            if (e.aliveList.isValid()) m_device.destroy(e.aliveList);
            if (e.drawArgs.isValid())  m_device.destroy(e.drawArgs);
            if (e.trailBuf.isValid())  m_device.destroy(e.trailBuf);
            if (e.look.isValid())      m_device.destroy(e.look);
            for (BufferHandle& q : e.eventQueue) if (q.isValid()) m_device.destroy(q);
        }
        if (m_deadCounts.isValid()) m_device.destroy(m_deadCounts);
        for (BufferHandle& b : m_combinedLights) if (b.isValid()) m_device.destroy(b);
        for (gfx::TextureHandle t : { m_curlNoiseTex, m_flipbookSmokeTex, m_flipbookSmokeMvTex })
            if (t.isValid()) m_device.destroy(t);

        auto& pc = m_device.pipelines();
        for (const auto& [hash, h] : m_programs) pc.destroy(h);
        for (PipelineHandle h : { m_initPso, m_clearArgsPso, m_simPso, m_deadCountPso, m_eventClearPso,
                                  m_lightClearPso, m_lightGatherPso, m_lightCopyPso, m_lightSelectPso,
                                  m_fogClearPso, m_fogSplatPso, m_ribbonFogSplatPso,
                                  m_renderAdditive, m_renderAlpha, m_renderOit, m_oitResolve,
                                  m_ribbonAdditive, m_ribbonAlpha, m_meshOpaque, m_meshAdditive, m_meshAlpha })
        {
            pc.destroy(h);
        }
    }

    void ParticleSystem::createProceduralResources()
    {
        // 1. 32^3 tiled divergence-free 3D curl noise volume (256 KiB RGBA16F)
        {
            std::vector<Vec3> field;
            generateTiledCurlNoise3D(kCurlNoiseDim, field);
            std::vector<u16> packed(field.size() * 4, 0u);
            for (usize i = 0; i < field.size(); ++i)
            {
                packed[i * 4 + 0] = floatToHalf(field[i].x);
                packed[i * 4 + 1] = floatToHalf(field[i].y);
                packed[i * 4 + 2] = floatToHalf(field[i].z);
                packed[i * 4 + 3] = 0u;
            }
            TextureDesc td{};
            td.dimension        = TextureDimension::Texture3D;
            td.width            = kCurlNoiseDim;
            td.height           = kCurlNoiseDim;
            td.depthOrArraySize = kCurlNoiseDim;
            td.format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.usage            = TextureUsage::ShaderResource;
            td.name             = "Particles.CurlNoise3D";
            m_curlNoiseTex = m_device.createTexture(td);
            const SubresourceData sub{ packed.data(), u64{ kCurlNoiseDim } * 8, u64{ kCurlNoiseDim } * kCurlNoiseDim * 8 };
            m_device.uploads().uploadTexture(m_curlNoiseTex, { &sub, 1 });
        }

        // 2. 8x8 billowing smoke puff flipbook (512x512 RGBA8) + motion-vector atlas (512x512 RG8)
        {
            std::vector<u8> rgba, mv;
            generateSmokeFlipbookAtlas(kFlipbookGrid, kFlipbookTilePx, rgba, mv);
            const u32 atlasDim = kFlipbookGrid * kFlipbookTilePx;

            TextureDesc td{};
            td.width  = atlasDim;
            td.height = atlasDim;
            td.format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.usage  = TextureUsage::ShaderResource;
            td.name   = "Particles.SmokeFlipbook";
            m_flipbookSmokeTex = m_device.createTexture(td);
            const SubresourceData subA{ rgba.data(), u64{ atlasDim } * 4, u64{ atlasDim } * atlasDim * 4 };
            m_device.uploads().uploadTexture(m_flipbookSmokeTex, { &subA, 1 });

            TextureDesc mvTd{};
            mvTd.width  = atlasDim;
            mvTd.height = atlasDim;
            mvTd.format = DXGI_FORMAT_R8G8_UNORM;
            mvTd.usage  = TextureUsage::ShaderResource;
            mvTd.name   = "Particles.SmokeFlipbookMV";
            m_flipbookSmokeMvTex = m_device.createTexture(mvTd);
            const SubresourceData subM{ mv.data(), u64{ atlasDim } * 2, u64{ atlasDim } * atlasDim * 2 };
            m_device.uploads().uploadTexture(m_flipbookSmokeMvTex, { &subM, 1 });
        }
    }

    namespace
    {
        // Emitters of entities and layers of effects (T25.5).
        template <typename Fn>
        void eachEmitter(Scene& scene, Fn&& fn)
        {
            scene.registry().each<ParticleEmitterComponent, TransformComponent>([&](ecs::EntityId, ParticleEmitterComponent& pe, TransformComponent&) { fn(pe); });
            scene.registry().each<EffectComponent, TransformComponent>([&](ecs::EntityId, EffectComponent& c, TransformComponent&) {
                if (c.state) for (vfx::LayerState& l : c.state->layers) if (l.on) fn(l.emitter); });
        }
    }

    bool ParticleSystem::hasFogInjectingEmitters(Scene& scene, bool /*rivers*/) const
    {
        bool any = false;
        eachEmitter(scene, [&](ParticleEmitterComponent& pe) {
            if (pe.injectFog && pe.fogDensity > 1e-4f) any = true;
        });
        return any;
    }

    bool ParticleSystem::hasCollidingEmitters(Scene& scene) const
    {
        bool any = false;
        eachEmitter(scene, [&](ParticleEmitterComponent& pe) {
            if (pe.collisionEnabled && pe.ribbonMode != ParticleRibbonMode::EmitterStrip) any = true;
        });
        return any;
    }

    bool ParticleSystem::hasLightEmittingEmitters(Scene& scene) const
    {
        bool any = false;
        eachEmitter(scene, [&](ParticleEmitterComponent& pe) {
            if (pe.emitLights && pe.lightIntensity > 1e-4f && pe.lightRange > 0.05f && pe.ribbonMode != ParticleRibbonMode::EmitterStrip)
                any = true;
        });
        return any;
    }

    ParticleSystem::CombinedLightBuffer ParticleSystem::prepareCombinedLightBuffer(u32 totalLightCount)
    {
        const u32 slot = m_device.frameSlot();
        const u32 want = (std::max)(totalLightCount, 64u);
        if (!m_combinedLights[slot].isValid() || m_combinedLightCaps[slot] < want)
        {
            if (m_combinedLights[slot].isValid()) m_device.destroy(m_combinedLights[slot]);
            const u32 cap = (want + 255u) & ~255u;
            BufferDesc bd{};
            bd.size   = static_cast<u64>(cap) * 64;  // sizeof(Light) == 64
            bd.stride = 64;
            bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            bd.name   = "Particles.CombinedLights";
            m_combinedLights[slot]    = m_device.createBuffer(bd);
            m_combinedLightCaps[slot] = cap;
        }
        return { m_combinedLights[slot], m_device.get(m_combinedLights[slot]).srv };
    }

    ParticleSystem::EmitterGpu& ParticleSystem::ensureEmitter(u64 key, u32 capacity, bool needTrail, bool needEvents, bool needLook)
    {
        capacity = std::clamp(capacity, 64u, 65536u);
        EmitterGpu& e = m_emitters[key];
        const bool reallocMain = !e.particles.isValid() || e.capacity != capacity;
        if (reallocMain)
        {
            if (e.particles.isValid()) m_device.destroy(e.particles);
            if (e.aliveList.isValid()) m_device.destroy(e.aliveList);
            if (e.drawArgs.isValid())  m_device.destroy(e.drawArgs);
            if (e.trailBuf.isValid())  { m_device.destroy(e.trailBuf); e.trailBuf = {}; e.hasTrail = false; }
            if (e.look.isValid())      { m_device.destroy(e.look); e.look = {}; }

            BufferDesc pd{};
            pd.size   = static_cast<u64>(capacity) * 48;
            pd.stride = 48;
            pd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            pd.name   = "Particles.Pool";
            e.particles = m_device.createBuffer(pd);

            BufferDesc ad{};
            ad.size   = static_cast<u64>(capacity) * 4;
            ad.stride = 4;
            ad.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            ad.name   = "Particles.AliveList";
            e.aliveList = m_device.createBuffer(ad);

            BufferDesc dd{};
            dd.size   = 32;  // 8 dwords: fits both DrawIndirect (20 B) and DrawIndexedIndirect (24 B) + emitCounter @24
            dd.stride = 0;
            dd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess | BufferUsage::IndirectArgs;
            dd.name   = "Particles.DrawArgs";
            e.drawArgs    = m_device.createBuffer(dd);
            e.capacity    = capacity;
            e.initialized = false;
        }
        if (needTrail && !e.trailBuf.isValid())
        {
            BufferDesc td{};
            td.size   = static_cast<u64>(capacity) * kTrailSamples * sizeof(RibbonSampleGpu);
            td.stride = sizeof(RibbonSampleGpu);
            td.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            td.name   = "Particles.TrailSamples";
            e.trailBuf = m_device.createBuffer(td);
            e.hasTrail = true;
        }
        if (needLook && !e.look.isValid())
        {
            BufferDesc ld{};
            ld.size   = static_cast<u64>(capacity) * 16;
            ld.stride = 16;
            ld.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            ld.name   = "Particles.Looks";
            e.look = m_device.createBuffer(ld);
        }
        if (needEvents && !e.eventQueue[0].isValid())
        {
            for (u32 i = 0; i < 2; ++i)
            {
                BufferDesc ed{};
                ed.size   = 16u + static_cast<u64>(kMaxEventsPerEmitter) * 32u;
                ed.stride = 0;  // raw RWByteAddressBuffer
                ed.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                ed.name   = i == 0 ? "Particles.Events0" : "Particles.Events1";
                e.eventQueue[i] = m_device.createBuffer(ed);
            }
            e.eventPing = 0;
            e.hasEvents = true;
        }
        return e;
    }

    // ---- T25.5: the programs of effect layers ------------------------------------------------
    static ShaderDesc programDesc(const vfx::Program& p)
    {
        ShaderDesc d;
        d.file    = std::format("World/Effect_{:016X}.hlsl", p.hash);
        d.entry   = "ParticleSimCS";
        d.profile = "cs_6_6";
        d.source  = p.code;
        return d;
    }

    PipelineHandle ParticleSystem::programOf(const vfx::Program& p)
    {
        PipelineHandle& h = m_programs[p.hash];
        if (!h.isValid()) h = m_device.pipelines().createCompute({ std::format("Effect.{:016X}", p.hash), programDesc(p) }, true);
        return h;
    }

    // Asked for as soon as the effect is known: nothing waits when it plays first, and a packaged game has them all.
    void ParticleSystem::prepareEffects(const content::AssetDatabase& assets)
    {
        if (m_preparedEffects == assets.effectChanges()) return;
        m_preparedEffects = assets.effectChanges();
        for (const u64 id : assets.effects())
            if (const content::EffectAsset* e = assets.effect(id))
                for (const auto& p : e->programs) if (!p->code.empty()) (void)programOf(*p);
    }

    bool ParticleSystem::effectReady(const vfx::Program& p) { return p.code.empty() || m_device.pipelines().get(programOf(p)) != nullptr; }

    std::string ParticleSystem::effectError(const vfx::Program& p)
    {
        if (p.code.empty() || !m_device.pipelines().hasFailed(programOf(p))) return {};
        const std::string why = compileNow(p);
        return why.empty() ? "the graphics card does not take it" : why;
    }

    std::string ParticleSystem::compileNow(const vfx::Program& p)
    {
        const auto r = m_device.shaders().compile(programDesc(p));
        return r ? std::string() : r.error();
    }

    ParticleFrame ParticleSystem::addSimPasses(RenderGraph& graph, Scene& scene, const DVec3& renderOrigin, f32 dt,
                                               const detail::WorldViewCB& viewCb, const ParticleSimInputs& in)
    {
        ParticleFrame out{};
        out.litParticles       = in.litParticles;
        out.particleFog        = in.particleFog && in.fogEnabled;
        out.particleFeatures   = in.particleFeatures;
        out.particleLightSlots = in.particleLightSlots;
        if (in.simulate)
        {
            m_stats = {};
            m_stats.lightSlots = in.particleLightSlots;
        }

        const u64 frameIdx = m_device.frameIndex();

        // Map emitter names -> EntityId for GPU event targeting (T14.2)
        std::unordered_map<std::string, u64> emitterByName;
        std::unordered_map<u64, bool> receivesEvents;
        bool anyEvents = false;  // the names cost allocations: only look them up when an emitter really sends events
        if (in.particleFeatures)
            scene.registry().each<ParticleEmitterComponent, TransformComponent>([&](ecs::EntityId, ParticleEmitterComponent& pe, TransformComponent&) {
                anyEvents |= pe.eventTrigger != ParticleEventTrigger::None && !pe.eventTargetEntity.empty();
            });
        if (anyEvents)
        {
            scene.registry().each<ParticleEmitterComponent, TransformComponent>([&](ecs::EntityId e, ParticleEmitterComponent& pe, TransformComponent&) {
                if (pe.ribbonMode != ParticleRibbonMode::EmitterStrip)
                    emitterByName[scene.name(e)] = e.pack();
            });
            scene.registry().each<ParticleEmitterComponent, TransformComponent>([&](ecs::EntityId, ParticleEmitterComponent& pe, TransformComponent&) {
                if (pe.eventTrigger != ParticleEventTrigger::None && !pe.eventTargetEntity.empty())
                {
                    if (auto it = emitterByName.find(pe.eventTargetEntity); it != emitterByName.end())
                        receivesEvents[it->second] = true;
                }
            });
        }

        struct PendingJob
        {
            ParticleCB cb{};
            RGBuffer particles, aliveList, drawArgs, trailBuf;
            RGBuffer readEvent, writeEvent;
            RGBuffer look;                   // T25.5
            PipelineHandle program;          // of an effect layer
            u32 ahead{ 0 };                  // steps before it is first seen
            f32 aheadRate{ 0.0f }, aheadStep{ 0.0f };
            u64 targetEventKey{ 0 };
            bool needInit{ false };
            bool additive{ true };
            bool fogCoupled{ false };
            bool castsSmokeShadow{ false };
            bool isTrail{ false };
            bool isMesh{ false };
            bool emitLights{ false };
            bool clearReadEvent{ false };
        };
        std::vector<PendingJob> pending;
        std::unordered_map<u64, std::pair<RGBuffer, RGBuffer>> importedEventQueues;  // key -> (readQueue, writeQueue)
        std::vector<RGBuffer> eventQueuesToClear;

        auto ensureEventPair = [&](u64 key, EmitterGpu& gpu) -> std::pair<RGBuffer, RGBuffer> {
            auto it = importedEventQueues.find(key);
            if (it != importedEventQueues.end()) return it->second;
            const u32 readIdx  = gpu.eventPing;
            const u32 writeIdx = gpu.eventPing ^ 1u;
            RGBuffer r = graph.importBuffer(gpu.eventQueue[readIdx]);
            RGBuffer w = graph.importBuffer(gpu.eventQueue[writeIdx]);
            importedEventQueues[key] = { r, w };
            eventQueuesToClear.push_back(w);
            if (!gpu.initialized) eventQueuesToClear.push_back(r);
            return { r, w };
        };

        struct OfEffect { vfx::LayerState& layer; vfx::EffectState& state; PipelineHandle program; u64 target; };
        auto emit = [&](u64 key, u32 seed, ParticleEmitterComponent& pe, TransformComponent& tr, bool spray, const OfEffect* fx) {

            // T14.2: EmitterStrip ribbon (sword slash / moving strip with sub-frame Hermite + SLERP arc interpolation)
            if (!spray && in.particleFeatures && pe.ribbonMode == ParticleRibbonMode::EmitterStrip)
            {
                RibbonState& rs = m_ribbons[key];
                rs.lastFrame = frameIdx;

                const DVec3 curPos = tr.worldPosition;
                const Vec3 upRaw = tr.world.transformVector({ 0, 1, 0 });
                const Vec3 curUp = upRaw.lengthSq() > 1e-6f ? upRaw.normalized() : Vec3{ 0, 1, 0 };
                const f32 bladeLen = (std::max)(pe.ribbonBladeLength, 0.0f);
                const bool fixedBlade = bladeLen > 1e-3f;
                const f32 maxLife = (std::max)(pe.lifetimeMax, 0.05f);

                if (in.simulate && dt > 0.0f)
                {
                    for (RibbonSampleCpu& s : rs.samples) s.age += dt;
                    while (!rs.samples.empty() && rs.samples.front().age > maxLife)
                        rs.samples.pop_front();

                    if (!pe.playing)
                    {
                        rs.hasPrev = false;
                    }
                    else
                    {
                    const DVec3 curMid = fixedBlade ? (curPos + DVec3(curUp) * (0.5 * bladeLen)) : curPos;
                    if (!rs.hasPrev)
                    {
                        rs.prevPos = curMid;
                        rs.prevUp  = curUp;
                        rs.prevVel = { 0, 0, 0 };
                        rs.hasPrev = true;
                        RibbonSampleCpu s{};
                        s.pos     = curMid;
                        s.sideVec = fixedBlade ? (curUp * (0.5f * bladeLen)) : curUp;
                        s.age     = 0.0f;
                        s.arcLen  = rs.totalArcLen;
                        rs.samples.push_back(s);
                    }
                    else
                    {
                        const Vec3 delta = (curMid - rs.prevPos).toFloat();
                        const f32 midDist = delta.length();
                        const Vec3 curTip = (curPos + DVec3(curUp) * bladeLen).toFloat();
                        const Vec3 prevTip = (rs.prevPos + DVec3(rs.prevUp) * (0.5 * bladeLen)).toFloat();
                        const f32 tipDist = fixedBlade ? (curTip - prevTip).length() : midDist;
                        const f32 maxMove = (std::max)(midDist, tipDist);
                        const f32 segTarget = std::clamp(pe.ribbonSegmentLength, 0.01f, 1.0f);

                        // Teleport / loop reset guard: if emitter jumped > 3 m in one frame, start fresh arc!
                        if (maxMove > 3.0f)
                        {
                            rs.samples.clear();
                            rs.prevPos = curMid;
                            rs.prevUp  = curUp;
                            rs.prevVel = { 0, 0, 0 };
                            RibbonSampleCpu s{};
                            s.pos     = curMid;
                            s.sideVec = fixedBlade ? (curUp * (0.5f * bladeLen)) : curUp;
                            s.age     = 0.0f;
                            s.arcLen  = rs.totalArcLen;
                            rs.samples.push_back(s);
                        }
                        else if (maxMove > 1e-4f)
                        {
                            const u32 steps = std::clamp(static_cast<u32>(std::ceil(maxMove / segTarget)), 1u, 16u);
                            const Vec3 p0 = rs.prevPos.toFloat();
                            const Vec3 p1 = curMid.toFloat();
                            const Vec3 curVel = delta / (std::max)(dt, 1e-4f);
                            const Vec3 m0 = (rs.prevVel.lengthSq() > 1e-6f ? rs.prevVel : curVel) * dt;
                            const Vec3 m1 = curVel * dt;

                            DVec3 lastP = rs.prevPos;
                            for (u32 st = 1; st <= steps; ++st)
                            {
                                const f32 t = static_cast<f32>(st) / static_cast<f32>(steps);
                                const f32 t2 = t * t, t3 = t2 * t;
                                // Cubic Hermite arc interpolation keeps fast swings smooth even at 30 fps
                                const f32 h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
                                const f32 h10 = t3 - 2.0f * t2 + t;
                                const f32 h01 = -2.0f * t3 + 3.0f * t2;
                                const f32 h11 = t3 - t2;
                                const DVec3 pt = DVec3(p0 * h00 + m0 * h10 + p1 * h01 + m1 * h11);
                                const Vec3 uDir = slerpUnit(rs.prevUp, curUp, t);
                                const f32 chord = (pt - lastP).toFloat().length();
                                rs.totalArcLen += chord;
                                lastP = pt;

                                RibbonSampleCpu s{};
                                s.pos     = pt;
                                s.sideVec = fixedBlade ? (uDir * (0.5f * bladeLen)) : uDir;
                                s.age     = (1.0f - t) * dt;
                                s.arcLen  = rs.totalArcLen;
                                rs.samples.push_back(s);
                                if (rs.samples.size() > kMaxRibbonSamples) rs.samples.pop_front();
                            }
                            rs.prevPos = curMid;
                            rs.prevUp  = curUp;
                            rs.prevVel = curVel;
                        }
                    }
                    }
                }

                if (rs.samples.size() >= 2)
                {
                    std::vector<RibbonSampleGpu> gpuSamples(rs.samples.size());
                    for (usize i = 0; i < rs.samples.size(); ++i)
                    {
                        const RibbonSampleCpu& src = rs.samples[i];
                        RibbonSampleGpu& dst = gpuSamples[i];
                        dst.pos    = (src.pos - renderOrigin).toFloat();
                        dst.age    = src.age;
                        dst.arcLen = src.arcLen;
                        if (fixedBlade)
                        {
                            dst.sideVec = src.sideVec;
                        }
                        else
                        {
                            const usize iPrev = i > 0 ? i - 1 : 0;
                            const usize iNext = (i + 1 < rs.samples.size()) ? i + 1 : rs.samples.size() - 1;
                            const Vec3 tang = (rs.samples[iNext].pos - rs.samples[iPrev].pos).toFloat();
                            dst.sideVec = tang.lengthSq() > 1e-8f ? tang.normalized() : Vec3{ 0, 1, 0 };
                        }
                    }

                    const bool isLit = !pe.additive && pe.lit;
                    const bool fogCoupled = out.particleFog && pe.injectFog && pe.fogDensity > 1e-4f;
                    const f32 ei = (std::max)(pe.emissiveIntensity, 0.0f);
                    const f32 colorScale = (in.litParticles && isLit) ? 1.0f : ei;

                    ParticleCB cb{};
                    cb.colorStart      = Vec4(pe.colorStart * colorScale, (std::max)(pe.sizeStart, 0.01f));
                    cb.colorEnd        = Vec4(pe.colorEnd * colorScale, (std::max)(pe.sizeEnd, 0.005f));
                    cb.simParams       = Vec4(dt, 0.0f, (std::max)(pe.lifetimeMin, 0.05f), maxLife);
                    cb.speedParams     = Vec4(0, 0, static_cast<f32>(scene.playTime()), 0);
                    cb.flags           = (isLit ? kPartFlagLit : 0u) | (pe.additive ? kPartFlagAdditive : 0u) |
                                         (fogCoupled ? kPartFlagFogCoupled : 0u) | (in.litParticles ? kPartFlagLitFeatureOn : 0u) |
                                         kPartFlagFeaturesOn | (fixedBlade ? kPartFlagRibbonFixed : 0u);
                    cb.lightParams     = Vec4(std::clamp(pe.phaseG, -0.85f, 0.90f), (std::max)(pe.selfShadow, 0.0f),
                                              std::clamp(pe.opacity, 0.0f, 1.0f), (std::max)(pe.fogDensity, 0.0f));
                    cb.lightEmitParams = Vec4(0, 0, (std::max)(pe.ribbonUvScale, 0.05f), 0);
                    cb.ribbonBufUav    = m_device.uploadFrameStructured(gpuSamples.data(), static_cast<u32>(gpuSamples.size()));
                    cb.meshInfoPacked  = (static_cast<u32>(gpuSamples.size()) << 16u) | 0xFFFFu;
                    cb.depthSrv        = kInvalidIndex;
                    cb.wetMaskSrv      = kInvalidIndex;
                    cb.fogVolumeSrv    = kInvalidIndex;
                    cb.particleFogUav  = kInvalidIndex;
                    cb.emitterIndex    = kInvalidIndex;
                    cb.emitterBoundsUav = kInvalidIndex;

                    ParticleFrame::RibbonJobRef rj{};
                    rj.sampleSrv   = cb.ribbonBufUav;
                    rj.sampleCount = static_cast<u32>(gpuSamples.size());
                    rj.additive    = pe.additive;
                    rj.fogCoupled  = fogCoupled;
                    std::memcpy(rj.cbData, &cb, sizeof(ParticleCB));
                    out.ribbonJobs.push_back(rj);
                }

                if (in.simulate)
                {
                    ++m_stats.emitters;
                    ++m_stats.ribbonEmitters;
                    m_stats.featuresActive = true;
                    if (in.litParticles && !pe.additive && pe.lit) m_stats.litActive = true;
                    if (out.particleFog && pe.injectFog && pe.fogDensity > 1e-4f) m_stats.fogCouplingActive = true;
                }
                return;
            }

            const u32 cap = std::clamp(pe.maxParticles, 64u, 65536u);
            const bool isTrail = !spray && in.particleFeatures && pe.ribbonMode == ParticleRibbonMode::ParticleTrail;
            const bool recvEv  = !spray && in.particleFeatures && (fx ? fx->layer.receives : receivesEvents.contains(key));
            EmitterGpu& gpu = ensureEmitter(key, cap, isTrail, recvEv, fx != nullptr);
            gpu.lastFrame = frameIdx;

            // Resolve optional mesh & material for mesh particles (T14.2)
            const content::MeshAsset* meshAsset = nullptr;
            u32 matIndex = 0xFFFFu;
            if (!spray && in.particleFeatures && in.assets && pe.mesh.id != 0)
            {
                meshAsset = in.assets->mesh(pe.mesh.id);
                if (meshAsset && meshAsset->indexCount == 0) meshAsset = nullptr;
                if (meshAsset && pe.material.id != 0)
                {
                    if (const content::MaterialAsset* ma = in.assets->material(pe.material.id))
                        matIndex = ma->tableIndex;
                }
            }
            const bool isMesh = (meshAsset != nullptr);

            // Resolve optional flipbook atlas (defaults to procedural 8x8 billowing smoke + MV when cols*rows > 1)
            const u32 fbCols = std::clamp(pe.flipbookCols, 1u, 16u);
            const u32 fbRows = std::clamp(pe.flipbookRows, 1u, 16u);
            const bool useFlipbook = !spray && !isTrail && !isMesh && in.particleFeatures && (fbCols * fbRows > 1u || (fx && pe.flipbookTexture.id != 0));
            u32 fbTexSrv = kInvalidIndex;
            u32 fbMvSrv  = kInvalidIndex;
            if (useFlipbook)
            {
                if (in.assets && pe.flipbookTexture.id != 0)
                {
                    if (const content::TextureAsset* ta = in.assets->texture(pe.flipbookTexture.id)) fbTexSrv = ta->srv;
                }
                if (fbTexSrv == kInvalidIndex && m_flipbookSmokeTex.isValid())
                {
                    fbTexSrv = m_device.get(m_flipbookSmokeTex).srv;
                    fbMvSrv  = m_flipbookSmokeMvTex.isValid() ? m_device.get(m_flipbookSmokeMvTex).srv : kInvalidIndex;
                }
                if (in.assets && pe.flipbookMotionTexture.id != 0)
                {
                    if (const content::TextureAsset* tm = in.assets->texture(pe.flipbookMotionTexture.id)) fbMvSrv = tm->srv;
                }
            }

            u32 emitCount = 0;
            if (in.simulate && pe.playing)
            {
                pe.emitCarry += (std::max)(pe.emissionRate, 0.0f) * dt;
                emitCount = static_cast<u32>(pe.emitCarry);
                pe.emitCarry -= static_cast<f32>(emitCount);
                emitCount += pe.pendingBurst + pe.burstCount;
                pe.pendingBurst = 0;
                pe.burstCount   = 0;
                emitCount = (std::min)(emitCount, cap);
            }

            PendingJob j{};
            j.needInit = !gpu.initialized;
            gpu.initialized = true;
            j.additive  = pe.additive;
            j.isTrail   = isTrail;
            j.isMesh    = isMesh;
            j.particles = graph.importBuffer(gpu.particles);
            j.aliveList = graph.importBuffer(gpu.aliveList);
            j.drawArgs  = graph.importBuffer(gpu.drawArgs);
            if (isTrail && gpu.trailBuf.isValid()) j.trailBuf = graph.importBuffer(gpu.trailBuf);
            if (recvEv && gpu.hasEvents)
            {
                auto [rEv, wEv] = ensureEventPair(key, gpu);
                j.readEvent = rEv;
                (void)wEv;
            }
            if (!spray && in.particleFeatures && pe.eventTrigger != ParticleEventTrigger::None && !pe.eventTargetEntity.empty())
            {
                if (auto it = emitterByName.find(pe.eventTargetEntity); it != emitterByName.end())
                    j.targetEventKey = it->second;
            }

            if (fx)
            {
                j.program = fx->program;
                j.look    = graph.importBuffer(gpu.look);
                if (in.particleFeatures) j.targetEventKey = fx->target;
                if (j.needInit && fx->state.prewarm > 0.0f)
                {
                    j.ahead     = std::clamp(static_cast<u32>(std::ceil(fx->state.prewarm * 20.0f)), 1u, 200u);
                    j.aheadStep = fx->state.prewarm / static_cast<f32>(j.ahead);
                    j.aheadRate = fx->layer.perSecond;
                }
            }

            const bool isLit = !pe.additive && pe.lit;
            const bool fogCoupled = out.particleFog && !spray && !isMesh && pe.injectFog && pe.fogDensity > 1e-4f;
            const bool useCollision = !spray && in.particleFeatures && pe.collisionEnabled && in.prevDepth.isValid();
            const bool useVortex = !spray && in.particleFeatures && (std::abs(pe.vortexStrength) > 1e-4f || std::abs(pe.vortexPull) > 1e-4f);
            const bool emitLights = !spray && in.particleFeatures && in.particleLightSlots > 0 && pe.emitLights && pe.lightIntensity > 1e-4f && pe.lightRange > 0.05f;
            j.fogCoupled = fogCoupled;
            j.emitLights = emitLights;
            j.castsSmokeShadow = in.litParticles && isLit && !spray && !isMesh && pe.selfShadow > 0.01f;

            const Vec3 upAxis = tr.world.transformVector({ 0, 1, 0 }).normalized();
            const Vec3 vAxis = pe.vortexAxis.lengthSq() > 1e-6f ? pe.vortexAxis.normalized() : Vec3{ 0, 1, 0 };
            const f32 ei = (std::max)(pe.emissiveIntensity, 0.0f);
            const f32 colorScale = (in.litParticles && isLit) ? 1.0f : ei;
            if (j.needInit) gpu.origin = renderOrigin;

            j.cb.originShift    = Vec4((renderOrigin - gpu.origin).toFloat(), (std::max)(pe.prewarmSeconds, 0.0f));
            gpu.origin          = renderOrigin;
            j.cb.curlOrigin     = Vec4(renderOrigin.toFloat(), (std::max)(pe.emissionRate, 0.0f));
            j.cb.emitterPos     = Vec4((tr.worldPosition - renderOrigin).toFloat(), (std::max)(pe.shapeRadius, 0.01f));
            j.cb.emitterForward = Vec4(upAxis.lengthSq() > 1e-4f ? upAxis : Vec3{ 0, 1, 0 }, std::clamp(pe.spreadDegrees, 0.0f, 180.0f) * kDegToRad);
            j.cb.gravityDrag    = Vec4(pe.gravity, (std::max)(pe.drag, 0.0f));
            j.cb.colorStart     = Vec4(pe.colorStart * colorScale, (std::max)(pe.sizeStart, 0.005f));
            j.cb.colorEnd       = Vec4(pe.colorEnd * colorScale, (std::max)(pe.sizeEnd, 0.002f));
            j.cb.simParams      = Vec4(in.simulate && pe.playing ? dt : 0.0f, pe.curlNoiseStrength,
                                       (std::max)(pe.lifetimeMin, 0.05f), (std::max)(pe.lifetimeMax, pe.lifetimeMin));
            j.cb.speedParams    = Vec4(pe.speedMin, (std::max)(pe.speedMax, pe.speedMin), static_cast<f32>(scene.playTime()), spray ? 1.f : 0.f);
            j.cb.maxParticles   = cap;
            j.cb.emitBudget     = emitCount;
            j.cb.shape          = static_cast<u32>(pe.shape);
            j.cb.frameSeed      = static_cast<u32>(frameIdx) ^ seed;
            j.cb.depthSrv       = kInvalidIndex;
            j.cb.deterministic  = in.deterministic ? 1u : 0u;
            j.cb.flags          = (isLit ? kPartFlagLit : 0u) | (pe.additive ? kPartFlagAdditive : 0u) |
                                  (fogCoupled ? kPartFlagFogCoupled : 0u) | (in.litParticles ? kPartFlagLitFeatureOn : 0u) |
                                  (spray ? kPartFlagSpray : 0u) | (in.particleFeatures ? kPartFlagFeaturesOn : 0u) |
                                  (useCollision ? kPartFlagCollision : 0u) | (useVortex ? kPartFlagVortex : 0u) |
                                  (useFlipbook ? kPartFlagFlipbook : 0u) | (isTrail ? kPartFlagRibbonTrail : 0u) |
                                  (isMesh ? kPartFlagMesh : 0u) | (emitLights ? kPartFlagEmitLights : 0u) | (fx ? kPartFlagEffect : 0u);
            j.cb.wetMaskSrv       = kInvalidIndex;
            j.cb.lightParams      = Vec4(std::clamp(pe.phaseG, -0.85f, 0.90f), (std::max)(pe.selfShadow, 0.0f),
                                         std::clamp(pe.opacity, 0.0f, 1.0f), (std::max)(pe.fogDensity, 0.0f));
            j.cb.fogVolumeSrv     = kInvalidIndex;
            j.cb.particleFogUav   = kInvalidIndex;
            j.cb.emitterIndex     = kInvalidIndex;
            j.cb.emitterBoundsUav = kInvalidIndex;
            // T14.2 fields
            j.cb.collisionParams  = Vec4(std::clamp(pe.collisionBounce, 0.0f, 1.0f), std::clamp(pe.collisionFriction, 0.0f, 1.0f),
                                         std::clamp(pe.collisionKillChance, 0.0f, 1.0f), (std::max)(pe.collisionThickness, 0.05f));
            j.cb.vortexAxisStr    = Vec4(vAxis, pe.vortexStrength);
            j.cb.vortexParams     = Vec4(pe.vortexPull, (std::max)(pe.vortexRadius, 0.1f), std::clamp(pe.vortexFalloff, 0.1f, 6.0f),
                                         std::clamp(pe.curlFrequency, 0.0f, 5.0f));
            j.cb.lightEmitParams  = Vec4((std::max)(pe.lightRange, 0.1f), (std::max)(pe.lightIntensity, 0.0f),
                                         (std::max)(pe.ribbonUvScale, 0.05f), (std::max)(pe.spinSpeed, 0.0f));
            j.cb.eventParams      = Vec4((std::max)(pe.eventInterval, 0.02f), std::clamp(pe.eventInheritVelocity, 0.0f, 2.0f),
                                         (std::max)(pe.flipbookFps, 0.0f), std::clamp(pe.flipbookMotionScale, 0.0f, 2.0f));
            j.cb.prevDepthSize    = Vec4(static_cast<f32>(in.prevDepthWidth), static_cast<f32>(in.prevDepthHeight),
                                         in.prevDepthWidth > 0 ? 1.0f / static_cast<f32>(in.prevDepthWidth) : 0.0f,
                                         in.prevDepthHeight > 0 ? 1.0f / static_cast<f32>(in.prevDepthHeight) : 0.0f);
            j.cb.prevInvViewProj  = in.prevInvViewProj;
            j.cb.prevDepthSrv     = kInvalidIndex;
            j.cb.curlTexSrv       = (in.particleFeatures && (fx || pe.curlFrequency > 1e-4f) && m_curlNoiseTex.isValid()) ? m_device.get(m_curlNoiseTex).srv : kInvalidIndex;
            j.cb.readEventSrv     = kInvalidIndex;
            j.cb.writeEventUav    = kInvalidIndex;
            j.cb.eventTrigger     = static_cast<u32>(pe.eventTrigger);
            j.cb.eventSpawnCount  = std::clamp(pe.eventSpawnCount, 1u, 16u);
            j.cb.flipbookDims     = (fbRows << 16u) | fbCols;
            j.cb.flipbookTexSrv   = fbTexSrv;
            j.cb.flipbookMvSrv    = fbMvSrv;
            j.cb.ribbonBufUav     = kInvalidIndex;
            j.cb.meshInfoPacked   = matIndex & 0xFFFFu;
            j.cb.meshIndexCount   = meshAsset ? meshAsset->indexCount : 0u;
            j.cb.meshFirstIndex   = meshAsset ? meshAsset->firstIndex : 0u;
            j.cb.meshBaseVertex   = meshAsset ? meshAsset->firstVertex : 0u;
            j.cb.lightCandUav     = kInvalidIndex;
            j.cb.lightCandCountUav = kInvalidIndex;
            j.cb.valuesSrv        = kInvalidIndex;
            j.cb.lookBuf          = kInvalidIndex;
            if (fx)
            {
                const f32 dtOf = j.cb.simParams.x;
                const Mat4& m = tr.world;
                const Vec3 x = m.transformVector({ 1, 0, 0 }), y = m.transformVector({ 0, 1, 0 }), z = m.transformVector({ 0, 0, 1 });
                const f32 size = std::cbrt((std::max)(x.length() * y.length() * z.length(), 1e-12f)) * fx->state.scale;
                const auto unit = [](const Vec3& v, const Vec3& otherwise) { return v.lengthSq() > 1e-12f ? v.normalized() : otherwise; };
                m_values.clear();
                m_values.push_back(Vec4(unit(x, { 1, 0, 0 }), size));
                m_values.push_back(Vec4(unit(y, { 0, 1, 0 }), fx->state.time));
                m_values.push_back(Vec4(unit(z, { 0, 0, 1 }), 0.0f));
                m_values.push_back(Vec4(fx->state.speed, 0.0f));
                m_values.push_back(Vec4(j.needInit ? Vec3{} : fx->layer.moved, 0.0f));
                static_assert(vfx::kFirstValue == 5);
                const std::vector<Vec4>& own = fx->layer.ready || !fx->layer.before ? fx->layer.values : fx->layer.beforeValues;
                m_values.insert(m_values.end(), own.begin(), own.end());
                j.cb.valuesSrv    = m_device.uploadFrameStructured(m_values.data(), static_cast<u32>(m_values.size()));
                j.cb.trailSeconds = fx->layer.trail;
                j.cb.originShift.w = 0.0f;
                if (in.simulate && dtOf > 0.0f) fx->layer.moved = {};
                if (in.simulate) ++m_stats.effectLayers;
            }

            pending.push_back(j);

            if (in.simulate)
            {
                ++m_stats.emitters;
                m_stats.maxParticles += cap;
                if (in.litParticles && isLit) m_stats.litActive = true;
                if (fogCoupled) m_stats.fogCouplingActive = true;
                if (isTrail) ++m_stats.ribbonEmitters;
                if (isMesh)  ++m_stats.meshEmitters;
                if (useCollision || useVortex || useFlipbook || isTrail || isMesh || emitLights || j.targetEventKey != 0 || recvEv)
                    m_stats.featuresActive = true;
            }
        };

        scene.registry().each<ParticleEmitterComponent, TransformComponent>([&](ecs::EntityId e, ParticleEmitterComponent& pe, TransformComponent& t) {
            emit(e.pack(), static_cast<u32>(e.pack()), pe, t, false, nullptr);
        });
        if (in.assets) prepareEffects(*in.assets);
        scene.registry().each<EffectComponent, TransformComponent>([&](ecs::EntityId e, EffectComponent& c, TransformComponent& t) {
            if (!c.state) return;
            // A new generation has its own particles; those of the old one go.
            const auto keyOf = [&](usize layer) { return e.pack() ^ (0x9E3779B97F4A7C15ull * (static_cast<u64>(c.state->generation) * 64 + layer + 1)); };
            for (usize i = 0; i < c.state->layers.size(); ++i)
            {
                vfx::LayerState& l = c.state->layers[i];
                if (!l.on) continue;
                PipelineHandle program;
                if (!l.strip)
                {
                    program = programOf(*l.program);
                    l.ready = m_device.pipelines().get(program) != nullptr;
                    if (!l.ready && l.before) program = programOf(*l.before);
                    if (!l.ready && !l.before) continue;  // its burst waits for it
                }
                else if (!in.particleFeatures) continue;
                const OfEffect fx{ l, *c.state, program, l.next >= 0 ? keyOf(static_cast<usize>(l.next)) : 0 };
                emit(keyOf(i), static_cast<u32>(e.pack() * 31 + i), l.emitter, t, false, l.strip ? nullptr : &fx);
            }
        });
        if (in.rivers)
        {
            eachWaterfall(scene, [&](ecs::EntityId id, TransformComponent& foot, float span) {
                ParticleEmitterComponent spray{};
                spray.shapeRadius       = std::clamp(span * 0.34f, 0.5f, 5.f);
                spray.emissionRate      = 1400;
                spray.lifetimeMin       = 0.25f;
                spray.lifetimeMax       = 0.84f;
                spray.gravity.y         = -9.81f;
                spray.spreadDegrees     = 58;
                spray.sizeStart         = 0.007f;
                spray.sizeEnd           = 0.004f;
                spray.colorStart        = { 0.86f, 0.90f, 0.92f };
                spray.colorEnd          = { 0.92f, 0.94f, 0.95f };
                spray.emissiveIntensity = 1;
                spray.additive          = false;
                spray.lit               = true;
                spray.phaseG            = 0.60f;
                spray.selfShadow        = 0.20f;
                spray.injectFog         = false;
                emit(~id.pack(), static_cast<u32>(id.pack()), spray, foot, true, nullptr);
            });
        }

        // Link outgoing event buffers now that all target emitters exist in m_emitters
        for (PendingJob& j : pending)
        {
            if (j.targetEventKey != 0)
            {
                if (auto it = m_emitters.find(j.targetEventKey); it != m_emitters.end() && it->second.hasEvents)
                {
                    auto [rEv, wEv] = ensureEventPair(j.targetEventKey, it->second);
                    j.writeEvent = wEv;
                    (void)rEv;
                }
            }
        }

        // Flip event ping-pong indices after simulating primary view so next frame reads what was written this frame
        if (in.simulate)
        {
            for (const auto& [k, pair] : importedEventQueues)
            {
                if (auto it = m_emitters.find(k); it != m_emitters.end())
                    it->second.eventPing ^= 1u;
            }
        }

        // Retire buffers for deleted emitters & ribbons
        for (auto it = m_emitters.begin(); it != m_emitters.end();)
        {
            if (it->second.lastFrame + kMaxFramesInFlight < frameIdx)
            {
                if (it->second.particles.isValid()) m_device.destroy(it->second.particles);
                if (it->second.aliveList.isValid()) m_device.destroy(it->second.aliveList);
                if (it->second.drawArgs.isValid())  m_device.destroy(it->second.drawArgs);
                if (it->second.trailBuf.isValid())  m_device.destroy(it->second.trailBuf);
                if (it->second.look.isValid())      m_device.destroy(it->second.look);
                for (BufferHandle& q : it->second.eventQueue) if (q.isValid()) m_device.destroy(q);
                it = m_emitters.erase(it);
            }
            else ++it;
        }
        for (auto it = m_ribbons.begin(); it != m_ribbons.end();)
        {
            if (it->second.lastFrame + kMaxFramesInFlight < frameIdx) it = m_ribbons.erase(it);
            else ++it;
        }

        const bool hasCombinedLights = in.particleFeatures && in.particleLightSlots > 0 && in.srcLightSrv != kInvalidIndex && in.totalLightCount > 0;
        if (pending.empty() && out.ribbonJobs.empty() && !hasCombinedLights) return out;

        // Smoke shadow casters in slots [0 .. smokeShadowCount)
        u32 smokeSlot = 0;
        for (PendingJob& j : pending)
        {
            if (j.castsSmokeShadow && smokeSlot < kMaxSmokeShadowCasters)
                j.cb.emitterIndex = smokeSlot++;
        }
        out.smokeShadowCount = smokeSlot;
        u32 nextSlot = smokeSlot;
        for (PendingJob& j : pending)
        {
            if (j.cb.emitterIndex == kInvalidIndex && nextSlot < kMaxBoundsEmitters)
                j.cb.emitterIndex = nextSlot++;
        }

        const bool needBounds = in.litParticles && nextSlot > 0;
        const bool anyCollision = std::any_of(pending.begin(), pending.end(), [](const PendingJob& j) { return (j.cb.flags & kPartFlagCollision) != 0u; });
        const bool anyFogSplat = out.particleFog &&
            m_device.pipelines().get(m_fogClearPso) != nullptr &&
            m_device.pipelines().get(m_fogSplatPso) != nullptr &&
            (std::any_of(pending.begin(), pending.end(), [](const PendingJob& j) { return j.fogCoupled; }) ||
             std::any_of(out.ribbonJobs.begin(), out.ribbonJobs.end(), [](const ParticleFrame::RibbonJobRef& r) { return r.fogCoupled; }));

        RGBuffer deadCounts{};
        if (in.deterministic && !pending.empty())
        {
            if (!m_deadCounts.isValid())
            {
                BufferDesc cd{};
                cd.size   = static_cast<u64>(kMaxParticleGroups) * 4;
                cd.stride = 4;
                cd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                cd.name   = "Particles.DeadCounts";
                m_deadCounts = m_device.createBuffer(cd);
            }
            deadCounts = graph.importBuffer(m_deadCounts);
        }

        // 1. GPU Compute Simulation + Depth Collisions + 3D Curl/Vortex + Events + Live Bounds
        if (!pending.empty())
        {
            struct SimData
            {
                std::vector<PendingJob> jobs;
                std::vector<RGBuffer> clearEvents;
                RGBuffer deadCounts, bounds;
                RGTexture prevDepth;
                bool deterministic{ false };
            };
            const SimData& sim = graph.addPass<SimData>("GPU Particles Sim", RGQueue::Graphics,
                [&](RGBuilder& b, SimData& d) {
                    b.computePass();
                    d.jobs = pending;
                    d.clearEvents = eventQueuesToClear;
                    for (RGBuffer& ev : d.clearEvents) ev = b.write(ev, RGAccess::UnorderedAccess);
                    for (PendingJob& j : d.jobs)
                    {
                        j.particles = b.write(j.particles, RGAccess::UnorderedAccess);
                        j.aliveList = b.write(j.aliveList, RGAccess::UnorderedAccess);
                        j.drawArgs  = b.write(j.drawArgs, RGAccess::UnorderedAccess);
                        if (j.trailBuf.isValid())   j.trailBuf   = b.write(j.trailBuf, RGAccess::UnorderedAccess);
                        if (j.look.isValid())       j.look       = b.write(j.look, RGAccess::UnorderedAccess);
                        if (j.readEvent.isValid())  j.readEvent  = b.read(j.readEvent);
                        if (j.writeEvent.isValid()) j.writeEvent = b.write(j.writeEvent, RGAccess::UnorderedAccess);
                    }
                    d.deterministic = in.deterministic;
                    if (in.deterministic) d.deadCounts = b.write(deadCounts, RGAccess::UnorderedAccess);
                    if (anyCollision && in.prevDepth.isValid()) d.prevDepth = b.read(in.prevDepth);
                    if (needBounds)
                    {
                        RGBufferDesc bd{};
                        bd.size   = static_cast<u64>(kMaxBoundsEmitters) * 32;
                        bd.stride = 0;
                        d.bounds  = b.write(b.createBuffer("Particles.Bounds", bd), RGAccess::UnorderedAccess);
                    }
                },
                [this, viewCb](const SimData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setViewConstants(viewCb);

                    // Clear write event queues for this frame
                    if (!d.clearEvents.empty())
                    {
                        cmd.setPipeline(m_eventClearPso);
                        if (cmd.hasValidPipeline())
                        {
                            for (const RGBuffer& ev : d.clearEvents)
                            {
                                const u32 p[1] = { ctx.uav(ev) };
                                cmd.setPushConstants(p, 1);
                                cmd.dispatch(1);
                                cmd.uavBarrier(ctx.buffer(ev).resource.Get());
                            }
                        }
                    }

                    const u32 boundsUav    = d.bounds.isValid() ? ctx.uav(d.bounds) : kInvalidIndex;
                    const u32 prevDepthSrv = d.prevDepth.isValid() ? ctx.srv(d.prevDepth) : kInvalidIndex;
                    for (const PendingJob& j : d.jobs)
                    {
                        ParticleCB cb = j.cb;
                        cb.particlesUav     = ctx.uav(j.particles);
                        cb.aliveListUav     = ctx.uav(j.aliveList);
                        cb.drawArgsUav      = ctx.uav(j.drawArgs);
                        cb.deadCountUav     = d.deterministic ? ctx.uav(d.deadCounts) : kInvalidIndex;
                        cb.emitterBoundsUav = boundsUav;
                        cb.prevDepthSrv     = prevDepthSrv;
                        cb.ribbonBufUav     = j.trailBuf.isValid() ? ctx.uav(j.trailBuf) : kInvalidIndex;
                        cb.readEventSrv     = j.readEvent.isValid() ? ctx.srv(j.readEvent) : kInvalidIndex;
                        cb.writeEventUav    = j.writeEvent.isValid() ? ctx.uav(j.writeEvent) : kInvalidIndex;
                        cb.lookBuf          = j.look.isValid() ? ctx.uav(j.look) : kInvalidIndex;

                        if (j.needInit)
                        {
                            cmd.setPipeline(m_initPso);
                            if (cmd.hasValidPipeline())
                            {
                                ParticleCB initCb = cb;
                                if (initCb.originShift.w > 0.0f)
                                {
                                    const f32 avgLife = 0.5f * (initCb.simParams.z + initCb.simParams.w);
                                    const f32 dur = (std::min)(initCb.originShift.w, avgLife);
                                    initCb.emitBudget = (std::min)(cb.maxParticles, static_cast<u32>(std::ceil(cb.curlOrigin.w * dur)));
                                }
                                else initCb.emitBudget = 0;
                                cmd.setPassConstants(initCb);
                                cmd.dispatch((cb.maxParticles + 63) / 64);
                                cmd.uavBarrier(ctx.buffer(j.particles).resource.Get());
                            }
                        }
                        // T25.5: what happened before it is first seen
                        f32 aheadCarry = 0.0f;
                        for (u32 step = 0; step < j.ahead; ++step)
                        {
                            ParticleCB a = cb;
                            aheadCarry += j.aheadRate * j.aheadStep;
                            a.emitBudget = static_cast<u32>(aheadCarry);
                            aheadCarry -= std::floor(aheadCarry);
                            a.simParams.x = j.aheadStep;
                            a.frameSeed   = cb.frameSeed ^ ((step + 1) * 2246822519u);
                            a.emitterBoundsUav = kInvalidIndex;
                            a.deterministic = 0;
                            a.deadCountUav  = kInvalidIndex;
                            a.readEventSrv  = kInvalidIndex;
                            a.writeEventUav = kInvalidIndex;
                            cmd.setPipeline(m_clearArgsPso);
                            if (!cmd.hasValidPipeline()) break;
                            cmd.setPassConstants(a);
                            cmd.dispatch(1);
                            cmd.uavBarrier(ctx.buffer(j.drawArgs).resource.Get());
                            cmd.setPipeline(j.program);
                            if (!cmd.hasValidPipeline()) break;
                            cmd.setPassConstants(a);
                            cmd.dispatch((cb.maxParticles + 63) / 64);
                            cmd.uavBarrier(ctx.buffer(j.particles).resource.Get());
                            cmd.uavBarrier(ctx.buffer(j.drawArgs).resource.Get());
                            cmd.uavBarrier(ctx.buffer(j.aliveList).resource.Get());
                            cmd.uavBarrier(ctx.buffer(j.look).resource.Get());
                            if (j.trailBuf.isValid()) cmd.uavBarrier(ctx.buffer(j.trailBuf).resource.Get());
                        }
                        cmd.setPipeline(m_clearArgsPso);
                        if (cmd.hasValidPipeline())
                        {
                            cmd.setPassConstants(cb);
                            cmd.dispatch(1);
                            cmd.uavBarrier(ctx.buffer(j.drawArgs).resource.Get());
                            if (d.bounds.isValid()) cmd.uavBarrier(ctx.buffer(d.bounds).resource.Get());
                        }
                        if (d.deterministic && (cb.emitBudget > 0 || j.readEvent.isValid()))
                        {
                            cmd.setPipeline(m_deadCountPso);
                            if (cmd.hasValidPipeline())
                            {
                                cmd.setPassConstants(cb);
                                cmd.dispatch((cb.maxParticles + 63) / 64);
                                cmd.uavBarrier(ctx.buffer(d.deadCounts).resource.Get());
                            }
                        }
                        cmd.setPipeline(j.program.isValid() ? j.program : m_simPso);
                        if (cmd.hasValidPipeline())
                        {
                            cmd.setPassConstants(cb);
                            cmd.dispatch((cb.maxParticles + 63) / 64);
                            if (d.deterministic && (cb.emitBudget > 0 || j.readEvent.isValid()))
                                cmd.uavBarrier(ctx.buffer(d.deadCounts).resource.Get());
                        }
                    }
                });

            out.emitterBounds = sim.bounds;
            out.jobs.reserve(sim.jobs.size());
            for (const PendingJob& j : sim.jobs)
            {
                ParticleFrame::JobRef ref{};
                ref.particles  = j.particles;
                ref.aliveList  = j.aliveList;
                ref.drawArgs   = j.drawArgs;
                ref.trailBuf   = j.trailBuf;
                ref.look       = j.look;
                ref.needInit   = j.needInit;
                ref.additive   = j.additive;
                ref.fogCoupled = j.fogCoupled;
                ref.isTrail    = j.isTrail;
                ref.isMesh     = j.isMesh;
                ref.emitLights = j.emitLights;
                std::memcpy(ref.cbData, &j.cb, sizeof(ParticleCB));
                out.jobs.push_back(ref);
            }
        }

        // 2. T14.2: GPU Top-N Particle Light Selection (zero readback, rank-faded, runs before LightGrid & Light Clusters)
        if (hasCombinedLights)
        {
            const BufferHandle combinedH = m_combinedLights[m_device.frameSlot()];
            if (combinedH.isValid())
            {
                const RGBuffer combinedNode = graph.importBuffer(combinedH);
                struct PartLightData
                {
                    RGBuffer cands, candCount, combinedLights;
                    std::vector<ParticleFrame::JobRef> emitters;
                };
                const PartLightData& pl = graph.addPass<PartLightData>("GPU Particle Lights", RGQueue::Graphics,
                    [&](RGBuilder& b, PartLightData& d) {
                        b.computePass();
                        d.cands          = b.write(b.createBuffer("Particles.LightCands", { u64{ kMaxLightCandidates } * 32, 32 }), RGAccess::UnorderedAccess);
                        d.candCount      = b.write(b.createBuffer("Particles.LightCandCount", { 16, 0 }), RGAccess::UnorderedAccess);
                        d.combinedLights = b.write(combinedNode, RGAccess::UnorderedAccess);
                        for (const ParticleFrame::JobRef& j : out.jobs)
                        {
                            if (!j.emitLights) continue;
                            ParticleFrame::JobRef k = j;
                            k.particles = b.read(j.particles);
                            k.aliveList = b.read(j.aliveList);
                            if (j.look.isValid()) k.look = b.read(j.look);
                            k.drawArgs  = b.read(j.drawArgs);
                            d.emitters.push_back(k);
                        }
                    },
                    [this, viewCb, srcLightSrv = in.srcLightSrv, sceneLocal = in.sceneLocalLightCount,
                     slots = in.particleLightSlots, totalLights = in.totalLightCount](const PartLightData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setViewConstants(viewCb);
                        const u32 candUav = ctx.uav(d.cands);
                        const u32 cntUav  = ctx.uav(d.candCount);
                        const u32 dstUav  = ctx.uav(d.combinedLights);

                        // A. Clear candidate counter
                        cmd.setPipeline(m_lightClearPso);
                        if (cmd.hasValidPipeline())
                        {
                            const u32 a[1] = { cntUav };
                            cmd.setPushConstants(a, 1);
                            cmd.dispatch(1);
                            cmd.uavBarrier(ctx.buffer(d.candCount).resource.Get());
                        }
                        // B. Copy scene local lights + emissive triangles into combined buffer
                        cmd.setPipeline(m_lightCopyPso);
                        if (cmd.hasValidPipeline())
                        {
                            const u32 a[3] = { srcLightSrv, dstUav, totalLights };
                            cmd.setPushConstants(a, 3);
                            cmd.dispatch((totalLights + 63) / 64);
                            cmd.uavBarrier(ctx.buffer(d.combinedLights).resource.Get());
                        }
                        // C. Gather live particle light candidates scored by brightness & proximity
                        cmd.setPipeline(m_lightGatherPso);
                        if (cmd.hasValidPipeline())
                        {
                            for (const ParticleFrame::JobRef& j : d.emitters)
                            {
                                ParticleCB cb{};
                                std::memcpy(&cb, j.cbData, sizeof(ParticleCB));
                                cb.particlesUav      = ctx.srv(j.particles);
                                cb.aliveListUav      = ctx.srv(j.aliveList);
                                if (j.look.isValid()) cb.lookBuf = ctx.srv(j.look);
                                cb.drawArgsUav       = ctx.srv(j.drawArgs);
                                cb.lightCandUav      = candUav;
                                cb.lightCandCountUav = cntUav;
                                cmd.setPassConstants(cb);
                                cmd.dispatch((cb.maxParticles + 63) / 64);
                            }
                            cmd.uavBarrier(ctx.buffer(d.cands).resource.Get());
                            cmd.uavBarrier(ctx.buffer(d.candCount).resource.Get());
                        }
                        // D. Single-group LDS bitonic top-N selection with smooth anti-flicker rank fade
                        cmd.setPipeline(m_lightSelectPso);
                        if (cmd.hasValidPipeline())
                        {
                            const u32 a[5] = { candUav, cntUav, dstUav, sceneLocal, slots };
                            cmd.setPushConstants(a, 5);
                            cmd.dispatch(1);
                        }
                    });
                out.combinedLights = pl.combinedLights;
            }
        }

        // 3. T14.1: Order-independent particle & ribbon froxel fog splatting (runs before FogMediaCS)
        if (anyFogSplat)
        {
            constexpr u32 kCellCount = kPartFogX * kPartFogY * kPartFogZ;
            struct FogSplatData
            {
                RGBuffer fogGrid;
                std::vector<ParticleFrame::JobRef> jobs;
                std::vector<ParticleFrame::RibbonJobRef> ribbons;
            };
            const FogSplatData& fs = graph.addPass<FogSplatData>("GPU Particles Fog Splat", RGQueue::Graphics,
                [&](RGBuilder& b, FogSplatData& d) {
                    b.computePass();
                    RGBufferDesc fd{};
                    fd.size   = static_cast<u64>(kCellCount) * 32;
                    fd.stride = 0;
                    d.fogGrid = b.write(b.createBuffer("Particles.FogGrid", fd), RGAccess::UnorderedAccess);
                    for (const ParticleFrame::JobRef& j : out.jobs)
                    {
                        if (!j.fogCoupled) continue;
                        ParticleFrame::JobRef k = j;
                        k.particles = b.read(j.particles);
                        k.aliveList = b.read(j.aliveList);
                        if (j.look.isValid()) k.look = b.read(j.look);
                        k.drawArgs  = b.read(j.drawArgs);
                        d.jobs.push_back(k);
                    }
                    for (const ParticleFrame::RibbonJobRef& r : out.ribbonJobs)
                    {
                        if (r.fogCoupled) d.ribbons.push_back(r);
                    }
                },
                [this, viewCb](const FogSplatData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setViewConstants(viewCb);
                    const u32 fogUav = ctx.uav(d.fogGrid);
                    cmd.setPipeline(m_fogClearPso);
                    if (cmd.hasValidPipeline())
                    {
                        const u32 clearPush[2] = { fogUav, kCellCount };
                        cmd.setPushConstants(clearPush, 2);
                        cmd.dispatch((kCellCount + 63) / 64);
                        cmd.uavBarrier(ctx.buffer(d.fogGrid).resource.Get());
                    }
                    cmd.setPipeline(m_fogSplatPso);
                    if (cmd.hasValidPipeline())
                    {
                        for (const ParticleFrame::JobRef& j : d.jobs)
                        {
                            ParticleCB cb{};
                            std::memcpy(&cb, j.cbData, sizeof(ParticleCB));
                            cb.particlesUav   = ctx.srv(j.particles);
                            cb.aliveListUav   = ctx.srv(j.aliveList);
                            if (j.look.isValid()) cb.lookBuf = ctx.srv(j.look);
                            cb.drawArgsUav    = ctx.srv(j.drawArgs);
                            cb.particleFogUav = fogUav;
                            cmd.setPassConstants(cb);
                            cmd.dispatch((cb.maxParticles + 63) / 64);
                        }
                    }
                    if (!d.ribbons.empty())
                    {
                        cmd.setPipeline(m_ribbonFogSplatPso);
                        if (cmd.hasValidPipeline())
                        {
                            for (const ParticleFrame::RibbonJobRef& r : d.ribbons)
                            {
                                ParticleCB cb{};
                                std::memcpy(&cb, r.cbData, sizeof(ParticleCB));
                                cb.particleFogUav = fogUav;
                                cmd.setPassConstants(cb);
                                cmd.dispatch((r.sampleCount + 63) / 64);
                            }
                        }
                    }
                });
            out.fogGrid = fs.fogGrid;
        }

        return out;
    }

    void ParticleSystem::addRenderPasses(RenderGraph& graph, const ParticleFrame& frame, const detail::WorldViewCB& viewCbIn,
                                         const ParticleLightingInputs& lighting, u32 width, u32 height,
                                         RGTexture sceneColor, RGTexture sceneDepth, bool oit, RGTexture* reactiveMask)
    {
        if (frame.jobs.empty() && frame.ribbonJobs.empty()) return;

        const bool anyMesh = std::any_of(frame.jobs.begin(), frame.jobs.end(), [](const ParticleFrame::JobRef& j) { return j.isMesh; });
        const bool anyOpaqueMesh = std::any_of(frame.jobs.begin(), frame.jobs.end(), [](const ParticleFrame::JobRef& j) { return j.isMesh && !j.additive; });
        const bool useOit = oit && m_device.pipelines().get(m_renderOit) && m_device.pipelines().get(m_oitResolve) &&
                            std::any_of(frame.jobs.begin(), frame.jobs.end(), [](const ParticleFrame::JobRef& j) { return !j.additive && !j.isTrail && !j.isMesh; });

        const bool hadReactive = reactiveMask && reactiveMask->isValid();
        RGTexture reactiveTex = hadReactive ? *reactiveMask : RGTexture{};

        auto declareLightingReads = [&](RGBuilder& b, ParticleLightingInputs& dst) {
            if (frame.litParticles)
            {
                if (lighting.shadowAtlas.isValid())    dst.shadowAtlas    = b.read(lighting.shadowAtlas);
                if (lighting.vsmPool.isValid())        dst.vsmPool        = b.read(lighting.vsmPool);
                if (lighting.vsmTable.isValid())       dst.vsmTable       = b.read(lighting.vsmTable);
                if (lighting.vsmTags.isValid())        dst.vsmTags        = b.read(lighting.vsmTags);
                if (lighting.ddgiIrr.isValid())        dst.ddgiIrr        = b.read(lighting.ddgiIrr);
                if (lighting.ddgiVis.isValid())        dst.ddgiVis        = b.read(lighting.ddgiVis);
                if (lighting.ddgiProbe.isValid())      dst.ddgiProbe      = b.read(lighting.ddgiProbe);
                if (lighting.clusterGrid.isValid())    dst.clusterGrid    = b.read(lighting.clusterGrid);
                if (lighting.clusterList.isValid())    dst.clusterList    = b.read(lighting.clusterList);
                if (lighting.fogVolume.isValid())      dst.fogVolume      = b.read(lighting.fogVolume);
                if (lighting.aerial.isValid())         dst.aerial         = b.read(lighting.aerial);
            }
            if (lighting.skyEnv.isValid())         dst.skyEnv         = b.read(lighting.skyEnv);
            if (lighting.skySh.isValid())          dst.skySh          = b.read(lighting.skySh);
            if (lighting.skyEnvPrev.isValid())     dst.skyEnvPrev     = b.read(lighting.skyEnvPrev);
            if (lighting.skyShPrev.isValid())      dst.skyShPrev      = b.read(lighting.skyShPrev);
            if (lighting.cloudShadow.isValid())    dst.cloudShadow    = b.read(lighting.cloudShadow);
            if (lighting.cloudShadowFar.isValid()) dst.cloudShadowFar = b.read(lighting.cloudShadowFar);
            if (lighting.wetMask.isValid())        dst.wetMask        = b.read(lighting.wetMask);
            if (anyMesh && lighting.vertices.isValid()) dst.vertices = b.read(lighting.vertices);
            if (anyMesh && lighting.indices.isValid())  dst.indices  = b.read(lighting.indices, RGAccess::IndexBuffer);
        };

        auto patchViewCb = [](detail::WorldViewCB cb, const ParticleLightingInputs& d, RGContext& ctx) {
            if (d.shadowAtlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.shadowAtlas);
            if (d.vsmPool.isValid())
            {
                cb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                cb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                cb.vsmTagSrv       = ctx.srv(d.vsmTags);
            }
            if (d.ddgiIrr.isValid())
            {
                cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
            }
            if (d.clusterGrid.isValid())
            {
                cb.clusterGridSrv  = ctx.srv(d.clusterGrid);
                cb.clusterIndexSrv = ctx.srv(d.clusterList);
            }
            return cb;
        };

        // 0. T14.2: Opaque Mesh Particles (depth-writing, GPU ExecuteIndirect DrawIndexed, before translucent billboards)
        if (anyOpaqueMesh && lighting.indices.isValid())
        {
            struct MeshPassData
            {
                RGTexture color, reactive, depth;
                RGBuffer bounds;
                ParticleLightingInputs light;
                std::vector<ParticleFrame::JobRef> jobs;
            };
            const MeshPassData& mp = graph.addPass<MeshPassData>("GPU Particles Mesh", RGQueue::Graphics,
                [&](RGBuilder& b, MeshPassData& d) {
                    d.color = b.write(sceneColor, RGAccess::RenderTarget);
                    if (!reactiveTex.isValid())
                    {
                        RGTextureDesc rd{};
                        rd.width  = width;
                        rd.height = height;
                        rd.format = DXGI_FORMAT_R8_UNORM;
                        reactiveTex = b.createTexture("ReactiveMask", rd);
                    }
                    d.reactive = b.write(reactiveTex, RGAccess::RenderTarget);
                    d.depth    = b.write(sceneDepth, RGAccess::DepthWrite);
                    if (frame.emitterBounds.isValid()) d.bounds = b.read(frame.emitterBounds);
                    declareLightingReads(b, d.light);
                    for (const ParticleFrame::JobRef& j : frame.jobs)
                    {
                        if (!j.isMesh || j.additive) continue;
                        ParticleFrame::JobRef k = j;
                        k.particles = b.read(j.particles);
                        k.aliveList = b.read(j.aliveList);
                        if (j.look.isValid()) k.look = b.read(j.look);
                        k.drawArgs  = b.read(j.drawArgs, RGAccess::IndirectArgs);
                        d.jobs.push_back(k);
                    }
                },
                [this, viewCbIn, width, height, clearReactive = !hadReactive, patchViewCb](const MeshPassData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { ctx.rtv(d.color), ctx.rtv(d.reactive) };
                    if (clearReactive)
                    {
                        const f32 zero[4] = { 0, 0, 0, 0 };
                        cmd.clearRenderTarget(rtvs[1], zero);
                    }
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth, false);
                    cmd.setRenderTargets(rtvs, &dsv);
                    cmd.setViewportAndScissor(width, height);
                    cmd.setViewConstants(patchViewCb(viewCbIn, d.light, ctx));
                    cmd.setIndexBuffer(ctx.buffer(d.light.indices));
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    cmd.setPipeline(m_meshOpaque);
                    if (!cmd.hasValidPipeline()) return;
                    const u32 fogSrv    = d.light.fogVolume.isValid() ? ctx.srv(d.light.fogVolume) : kInvalidIndex;
                    const u32 wetSrv    = d.light.wetMask.isValid() ? ctx.srv(d.light.wetMask) : kInvalidIndex;
                    const u32 boundsSrv = d.bounds.isValid() ? ctx.srv(d.bounds) : kInvalidIndex;
                    for (const ParticleFrame::JobRef& j : d.jobs)
                    {
                        ParticleCB cb{};
                        std::memcpy(&cb, j.cbData, sizeof(ParticleCB));
                        cb.particlesUav     = ctx.srv(j.particles);
                        cb.aliveListUav     = ctx.srv(j.aliveList);
                        if (j.look.isValid()) cb.lookBuf = ctx.srv(j.look);
                        cb.fogVolumeSrv     = fogSrv;
                        cb.wetMaskSrv       = wetSrv;
                        cb.emitterBoundsUav = boundsSrv;
                        cmd.setPassConstants(cb);
                        cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), 1, ctx.buffer(j.drawArgs), 0, nullptr, 0);
                    }
                });
            sceneColor  = mp.color;
            sceneDepth  = mp.depth;
            reactiveTex = mp.reactive;
            if (reactiveMask) *reactiveMask = reactiveTex;
        }

        // 1. Indirect HDR Billboards, Flipbooks, Ribbons/Trails, and Additive Mesh Particles
        const bool needMainRender = !frame.ribbonJobs.empty() ||
            std::any_of(frame.jobs.begin(), frame.jobs.end(), [&](const ParticleFrame::JobRef& j) {
                if (j.isMesh) return j.additive;
                return !(useOit && !j.additive && !j.isTrail);
            });
        const bool reactiveClearedByMesh = anyOpaqueMesh && lighting.indices.isValid();
        if (needMainRender)
        {
            struct RenderData
            {
                RGTexture color, reactive, depth;
                RGBuffer bounds;
                ParticleLightingInputs light;
                std::vector<ParticleFrame::JobRef> jobs;
                std::vector<ParticleFrame::RibbonJobRef> ribbons;
            };
            const RenderData& rpass = graph.addPass<RenderData>("GPU Particles Render", RGQueue::Graphics,
                [&](RGBuilder& b, RenderData& d) {
                    d.color = b.write(sceneColor, RGAccess::RenderTarget);
                    if (!reactiveTex.isValid())
                    {
                        RGTextureDesc rd{};
                        rd.width  = width;
                        rd.height = height;
                        rd.format = DXGI_FORMAT_R8_UNORM;
                        reactiveTex = b.createTexture("ReactiveMask", rd);
                    }
                    d.reactive = b.write(reactiveTex, RGAccess::RenderTarget);
                    d.depth = b.read(sceneDepth, RGAccess::DepthRead);
                    if (frame.emitterBounds.isValid()) d.bounds = b.read(frame.emitterBounds);
                    declareLightingReads(b, d.light);
                    d.ribbons = frame.ribbonJobs;
                    for (const ParticleFrame::JobRef& j : frame.jobs)
                    {
                        if (j.isMesh && !j.additive) continue;
                        if (useOit && !j.additive && !j.isTrail && !j.isMesh) continue;
                        ParticleFrame::JobRef k = j;
                        k.particles = b.read(j.particles);
                        k.aliveList = b.read(j.aliveList);
                        if (j.look.isValid()) k.look = b.read(j.look);
                        k.drawArgs  = b.read(j.drawArgs, RGAccess::IndirectArgs);
                        if (j.trailBuf.isValid()) k.trailBuf = b.read(j.trailBuf);
                        d.jobs.push_back(k);
                    }
                },
                [this, viewCbIn, width, height, clearReactive = !hadReactive && !reactiveClearedByMesh, patchViewCb](const RenderData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { ctx.rtv(d.color), ctx.rtv(d.reactive) };
                    if (clearReactive)
                    {
                        const f32 zero[4] = { 0, 0, 0, 0 };
                        cmd.clearRenderTarget(rtvs[1], zero);
                    }
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth, true);
                    cmd.setRenderTargets(rtvs, &dsv);
                    cmd.setViewportAndScissor(width, height);
                    cmd.setViewConstants(patchViewCb(viewCbIn, d.light, ctx));
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    const u32 depthSrv  = ctx.srv(d.depth);
                    const u32 fogSrv    = d.light.fogVolume.isValid() ? ctx.srv(d.light.fogVolume) : kInvalidIndex;
                    const u32 wetSrv    = d.light.wetMask.isValid() ? ctx.srv(d.light.wetMask) : kInvalidIndex;
                    const u32 boundsSrv = d.bounds.isValid() ? ctx.srv(d.bounds) : kInvalidIndex;

                    // Draw EmitterStrip ribbons (sword slashes / moving strips)
                    for (const ParticleFrame::RibbonJobRef& r : d.ribbons)
                    {
                        if (r.sampleCount < 2) continue;
                        cmd.setPipeline(r.additive ? m_ribbonAdditive : m_ribbonAlpha);
                        if (!cmd.hasValidPipeline()) continue;
                        ParticleCB cb{};
                        std::memcpy(&cb, r.cbData, sizeof(ParticleCB));
                        cb.depthSrv         = depthSrv;
                        cb.fogVolumeSrv     = fogSrv;
                        cb.wetMaskSrv       = wetSrv;
                        cb.emitterBoundsUav = boundsSrv;
                        cmd.setPassConstants(cb);
                        cmd.draw((r.sampleCount - 1u) * 6u, 1u);
                    }

                    // Draw billboards, flipbooks, per-particle trails, and additive mesh particles
                    bool indexBound = false;
                    for (const ParticleFrame::JobRef& j : d.jobs)
                    {
                        ParticleCB cb{};
                        std::memcpy(&cb, j.cbData, sizeof(ParticleCB));
                        cb.particlesUav     = ctx.srv(j.particles);
                        cb.aliveListUav     = ctx.srv(j.aliveList);
                        if (j.look.isValid()) cb.lookBuf = ctx.srv(j.look);
                        cb.depthSrv         = depthSrv;
                        cb.fogVolumeSrv     = fogSrv;
                        cb.wetMaskSrv       = wetSrv;
                        cb.emitterBoundsUav = boundsSrv;
                        if (j.trailBuf.isValid()) cb.ribbonBufUav = ctx.srv(j.trailBuf);

                        if (j.isMesh)
                        {
                            if (!d.light.indices.isValid()) continue;
                            cmd.setPipeline(m_meshAdditive);
                            if (!cmd.hasValidPipeline()) continue;
                            if (!indexBound) { cmd.setIndexBuffer(ctx.buffer(d.light.indices)); indexBound = true; }
                            cmd.setPassConstants(cb);
                            cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), 1, ctx.buffer(j.drawArgs), 0, nullptr, 0);
                        }
                        else if (j.isTrail)
                        {
                            cmd.setPipeline(j.additive ? m_ribbonAdditive : m_ribbonAlpha);
                            if (!cmd.hasValidPipeline()) continue;
                            cmd.setPassConstants(cb);
                            cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(j.drawArgs), 0, nullptr, 0);
                        }
                        else
                        {
                            cmd.setPipeline(j.additive ? m_renderAdditive : m_renderAlpha);
                            if (!cmd.hasValidPipeline()) continue;
                            cmd.setPassConstants(cb);
                            cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(j.drawArgs), 0, nullptr, 0);
                        }
                    }
                });
            sceneColor  = rpass.color;
            reactiveTex = rpass.reactive;
            if (reactiveMask) *reactiveMask = reactiveTex;
        }

        // 2. T8.3 option: weighted blended OIT for premultiplied billboard emitters
        if (!useOit) return;
        struct OitData
        {
            RGTexture accum, reveal, depth;
            RGBuffer bounds;
            ParticleLightingInputs light;
            std::vector<ParticleFrame::JobRef> jobs;
        };
        const OitData& oa = graph.addPass<OitData>("GPU Particles OIT Accum", RGQueue::Graphics,
            [&](RGBuilder& b, OitData& d) {
                RGTextureDesc ad{};
                ad.width  = width;
                ad.height = height;
                ad.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                RGTextureDesc rd = ad;
                rd.format = DXGI_FORMAT_R16_FLOAT;
                d.accum  = b.write(b.createTexture("ParticleOitAccum", ad), RGAccess::RenderTarget);
                d.reveal = b.write(b.createTexture("ParticleOitReveal", rd), RGAccess::RenderTarget);
                d.depth  = b.read(sceneDepth, RGAccess::DepthRead);
                if (frame.emitterBounds.isValid()) d.bounds = b.read(frame.emitterBounds);
                declareLightingReads(b, d.light);
                for (const ParticleFrame::JobRef& j : frame.jobs)
                {
                    if (j.additive || j.isTrail || j.isMesh) continue;
                    ParticleFrame::JobRef k = j;
                    k.particles = b.read(j.particles);
                    k.aliveList = b.read(j.aliveList);
                    if (j.look.isValid()) k.look = b.read(j.look);
                    k.drawArgs  = b.read(j.drawArgs, RGAccess::IndirectArgs);
                    d.jobs.push_back(k);
                }
            },
            [this, viewCbIn, width, height, patchViewCb](const OitData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { ctx.rtv(d.accum), ctx.rtv(d.reveal) };
                const f32 zero[4] = { 0, 0, 0, 0 }, one[4] = { 1, 1, 1, 1 };
                cmd.clearRenderTarget(rtvs[0], zero);
                cmd.clearRenderTarget(rtvs[1], one);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth, true);
                cmd.setRenderTargets(rtvs, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.setPipeline(m_renderOit);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(patchViewCb(viewCbIn, d.light, ctx));
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                const u32 depthSrv  = ctx.srv(d.depth);
                const u32 fogSrv    = d.light.fogVolume.isValid() ? ctx.srv(d.light.fogVolume) : kInvalidIndex;
                const u32 wetSrv    = d.light.wetMask.isValid() ? ctx.srv(d.light.wetMask) : kInvalidIndex;
                const u32 boundsSrv = d.bounds.isValid() ? ctx.srv(d.bounds) : kInvalidIndex;
                for (const ParticleFrame::JobRef& j : d.jobs)
                {
                    ParticleCB cb{};
                    std::memcpy(&cb, j.cbData, sizeof(ParticleCB));
                    cb.particlesUav     = ctx.srv(j.particles);
                    cb.aliveListUav     = ctx.srv(j.aliveList);
                    if (j.look.isValid()) cb.lookBuf = ctx.srv(j.look);
                    cb.depthSrv         = depthSrv;
                    cb.fogVolumeSrv     = fogSrv;
                    cb.wetMaskSrv       = wetSrv;
                    cb.emitterBoundsUav = boundsSrv;
                    cmd.setPassConstants(cb);
                    cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(j.drawArgs), 0, nullptr, 0);
                }
            });

        struct ResolveData { RGTexture color, reactive, accum, reveal; };
        const ResolveData& res = graph.addPass<ResolveData>("GPU Particles OIT Resolve", RGQueue::Graphics,
            [&](RGBuilder& b, ResolveData& d) {
                b.computePass();
                d.color    = b.write(sceneColor, RGAccess::UnorderedAccess);
                d.reactive = b.write(reactiveTex, RGAccess::UnorderedAccess);
                d.accum    = b.read(oa.accum);
                d.reveal   = b.read(oa.reveal);
            },
            [this, width, height](const ResolveData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_oitResolve);
                if (!cmd.hasValidPipeline()) return;
                const u32 a[6] = { ctx.uav(d.color), ctx.srv(d.accum), ctx.srv(d.reveal), width, height, ctx.uav(d.reactive) };
                cmd.setPushConstants(a, 6);
                cmd.dispatch((width + 7) / 8, (height + 7) / 8);
            });
        if (reactiveMask) *reactiveMask = res.reactive;
    }

    // ---- T14.2 CPU Self-Tests (invoked by --selftest) --------------------------------------
    bool ParticleSystem::runSelfTests(std::string& report)
    {
        bool ok = true;
        std::string msg;

        // 1. Flipbook atlas frame calculation (lifetime mode + looping FPS wrap + cell bounds)
        {
            const auto a0 = evalFlipbookFrame(8, 8, 0.0f, 0.0f, 0.0f);
            const auto aMid = evalFlipbookFrame(8, 8, 0.0f, 0.5f, 0.0f);
            const auto aEnd = evalFlipbookFrame(8, 8, 0.0f, 1.0f, 0.0f);
            const auto aWrap = evalFlipbookFrame(8, 8, 16.0f, 0.0f, 63.5f / 16.0f);
            const bool fbOk = (a0.f0 == 0 && a0.f1 == 1 && std::abs(a0.frac) < 1e-5f) &&
                              (aMid.f0 == 31 && aMid.f1 == 32 && std::abs(aMid.frac - 0.5f) < 1e-4f) &&
                              (aEnd.f0 == 63 && aEnd.f1 == 63) &&
                              (aWrap.f0 == 63 && aWrap.f1 == 0 && std::abs(aWrap.frac - 0.5f) < 1e-3f);
            ok = ok && fbOk;
            msg += std::format("flipbook={} ", fbOk ? "ok" : "FAIL");
        }

        // 2. Ribbon chronological ordering, non-stretching arc-length UVs, and 30 fps arc subdivision
        {
            const f32 dt30 = 1.0f / 30.0f;
            const f32 radius = 1.5f;
            std::vector<RibbonSampleCpu> samples;
            f32 totalArc = 0.0f;
            DVec3 prevP{ radius, 0.0, 0.0 };
            Vec3 prevUp{ 1.0f, 0.0f, 0.0f };
            Vec3 prevVel{ 0.0f, 0.0f, radius * 6.0f };
            samples.push_back({ prevP, prevUp * 0.75f, 0.0f, 0.0f });
            for (u32 step = 1; step <= 4; ++step)
            {
                // Variable angular speed (accelerating swing at 30 fps)
                const f32 ang = 0.35f * static_cast<f32>(step) + 0.08f * static_cast<f32>(step * step);
                for (auto& s : samples) s.age += dt30;
                const DVec3 curP{ radius * std::cos(ang), 0.0, radius * std::sin(ang) };
                const Vec3 curUp{ std::cos(ang), 0.0f, std::sin(ang) };
                const Vec3 delta = (curP - prevP).toFloat();
                const Vec3 curVel = delta / dt30;
                const u32 sub = std::clamp(static_cast<u32>(std::ceil(delta.length() / 0.08f)), 1u, 16u);
                const Vec3 p0 = prevP.toFloat(), p1 = curP.toFloat();
                const Vec3 m0 = prevVel * dt30, m1 = curVel * dt30;
                DVec3 lastP = prevP;
                for (u32 k = 1; k <= sub; ++k)
                {
                    const f32 t = static_cast<f32>(k) / static_cast<f32>(sub);
                    const f32 t2 = t * t, t3 = t2 * t;
                    const DVec3 pt = DVec3(p0 * (2 * t3 - 3 * t2 + 1) + m0 * (t3 - 2 * t2 + t) +
                                           p1 * (-2 * t3 + 3 * t2) + m1 * (t3 - t2));
                    totalArc += (pt - lastP).toFloat().length();
                    lastP = pt;
                    samples.push_back({ pt, slerpUnit(prevUp, curUp, t) * 0.75f, (1.0f - t) * dt30, totalArc });
                }
                prevP = curP; prevUp = curUp; prevVel = curVel;
            }
            bool orderOk = samples.size() >= 16;
            f32 maxRadErr = 0.0f;
            for (usize i = 1; i < samples.size(); ++i)
            {
                if (samples[i].age > samples[i - 1].age + 1e-5f) orderOk = false;
                if (samples[i].arcLen <= samples[i - 1].arcLen)  orderOk = false;
                const f32 r = static_cast<f32>(std::hypot(samples[i].pos.x, samples[i].pos.z));
                maxRadErr = (std::max)(maxRadErr, std::abs(r - radius));
            }
            const bool arcOk = orderOk && maxRadErr < radius * 0.08f && totalArc > radius * 2.0f;
            ok = ok && arcOk;
            msg += std::format("ribbon={} (n={}, radErr={:.3f}m) ", arcOk ? "ok" : "FAIL", samples.size(), maxRadErr);
        }

        // 3. 3D tiled curl noise zero divergence check across all 32^3 voxels
        {
            constexpr u32 D = kCurlNoiseDim;
            std::vector<Vec3> field;
            generateTiledCurlNoise3D(D, field);
            auto at = [&](i32 x, i32 y, i32 z) -> const Vec3& {
                const u32 wx = static_cast<u32>((x + static_cast<i32>(D)) % static_cast<i32>(D));
                const u32 wy = static_cast<u32>((y + static_cast<i32>(D)) % static_cast<i32>(D));
                const u32 wz = static_cast<u32>((z + static_cast<i32>(D)) % static_cast<i32>(D));
                return field[(static_cast<usize>(wz) * D + wy) * D + wx];
            };
            const f32 inv2h = 0.5f * static_cast<f32>(D) / kTwoPi;
            f32 maxDiv = 0.0f;
            f64 sumSq = 0.0;
            for (u32 z = 0; z < D; ++z)
            {
                for (u32 y = 0; y < D; ++y)
                {
                    for (u32 x = 0; x < D; ++x)
                    {
                        const i32 ix = static_cast<i32>(x), iy = static_cast<i32>(y), iz = static_cast<i32>(z);
                        const f32 div = (at(ix + 1, iy, iz).x - at(ix - 1, iy, iz).x +
                                         at(ix, iy + 1, iz).y - at(ix, iy - 1, iz).y +
                                         at(ix, iy, iz + 1).z - at(ix, iy, iz - 1).z) * inv2h;
                        maxDiv = (std::max)(maxDiv, std::abs(div));
                        sumSq += static_cast<f64>(at(ix, iy, iz).lengthSq());
                    }
                }
            }
            const f32 rms = static_cast<f32>(std::sqrt(sumSq / static_cast<f64>(field.size())));
            const bool curlOk = maxDiv < 1e-4f && rms > 0.5f;
            ok = ok && curlOk;
            msg += std::format("curlDiv={} (max={:.2e}, rms={:.2f})", curlOk ? "ok" : "FAIL", maxDiv, rms);
        }

        report = msg;
        return ok;
    }
}

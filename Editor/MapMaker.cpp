#include "MapMaker.h"

#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>

namespace acheron::editor
{
    using namespace acheron::world;
    namespace
    {
        constexpr u32 kInner = MapMaker::kPiece - 2 * MapMaker::kRim;
        constexpr f32 kHalfAngle = 6.0f * kDegToRad;  // of the lens: trees lean by a tenth of their height at the rim of a piece
        constexpr f32 kWidest = 440.0f;               // m a piece shows: from further away plants and water are not drawn any more
        constexpr u32 kLeast = 30, kMost = 900, kCalm = 10;  // frames
    }

    f32 MapMaker::groundAt(const Scene& scene, f64 x, f64 z, bool& land) const
    {
        f32 h = 0.0f;
        Vec3 normal;
        land = m_settings.size.y <= 0.0f && sampleSceneTerrain(scene, x, z, h, normal);
        return land ? h : static_cast<f32>(m_centre.y);
    }

    bool MapMaker::begin(const Scene& scene, ecs::EntityId map)
    {
        const auto* m = scene.isValid(map) ? scene.registry().tryGet<WorldMapComponent>(map) : nullptr;
        if (!m || m->size.x < 1.0f || m->size.z < 1.0f) return false;
        m_settings = *m;
        m_map      = map;
        m_centre   = scene.registry().get<TransformComponent>(map).worldPosition;
        const f32 pixels = static_cast<f32>(std::clamp(m->pixels, 256, 8192));
        m_metres = (std::max)(m->size.x, m->size.z) / pixels;
        const auto count = [&](f32 metres) { return (std::max)(static_cast<u32>(std::lround(metres / m_metres / 4.0f)) * 4u, 4u); };  // whole blocks of a cooked texture
        m_width  = count(m->size.x);
        m_height = count(m->size.z);
        m_inner  = (std::max)(static_cast<u32>((std::min)(static_cast<f32>(kInner), kWidest / m_metres)), 1u);
        m_fine   = static_cast<f64>(m_inner) * m_metres / kInner;
        m_across = (m_width + m_inner - 1) / m_inner;
        m_down   = (m_height + m_inner - 1) / m_inner;
        m_out.assign(static_cast<usize>(m_width) * m_height * 4, 255);
        m_ground.assign(static_cast<usize>(m_width) * m_height, -1e6f);
        m_away    = 0.5f * static_cast<f32>(kPiece * m_fine) / std::tan(kHalfAngle);
        m_piece   = 0;
        m_running = true;
        place(scene);
        return true;
    }

    void MapMaker::place(const Scene& scene)
    {
        const f64 px = (m_piece % m_across + 0.5) * m_inner, py = (m_piece / m_across + 0.5) * m_inner;
        m_middle = { m_centre.x - m_settings.size.x * 0.5 + px * m_metres, m_centre.y, m_centre.z + m_settings.size.z * 0.5 - py * m_metres };
        // Above the highest ground of the piece: nothing of it may lie beyond the rim of the picture.
        bool land = false, any = false;
        const f64 half = m_inner * 0.5 * m_metres;
        for (i32 j = -4; j <= 4; ++j)
            for (i32 i = -4; i <= 4; ++i)
                if (const f32 h = groundAt(scene, m_middle.x + half * i / 4.0, m_middle.z + half * j / 4.0, land); land) { m_middle.y = any ? (std::max)(m_middle.y, static_cast<f64>(h)) : h; any = true; }
        m_waited = m_calm = 0;
    }

    render::RenderView MapMaker::view() const
    {
        render::RenderView v{};
        v.width = v.height = kPiece;
        v.position  = m_middle + DVec3{ 0.0, static_cast<f64>(m_away), 0.0 };
        v.forward   = { 0, -1, 0 };
        v.fovY      = 2.0f * kHalfAngle;
        // A storey is cut open under its ceiling.
        v.nearPlane = m_settings.size.y > 0.0f ? (std::max)(m_away - m_settings.size.y * 0.5f, 0.05f) : (std::max)(m_away * 0.02f, 0.05f);
        v.groundFromNear = true;
        v.clear     = m_away * 0.9f;  // no air in between
        v.view       = render::RenderView::makeView(v.position, v.forward, { 0, 0, 1 });
        v.projection = render::RenderView::makeProjection(v.fovY, v.aspect, v.nearPlane);
        return v;
    }

    render::RenderSettings MapMaker::settings(const render::RenderSettings& own, const Scene& scene)
    {
        render::RenderSettings s = own;
        s.debugView = render::DebugView::Lit;
        s.autoExposure = s.localExposure = s.bloom = s.volumetricFog = s.volumetricClouds = s.cirrus = s.weather = s.godRays = false;
        s.motionBlur = s.depthOfField = s.lookZones = s.dynamicResolution = s.grid = s.selectionOutline = s.colorGrading = false;
        s.shadows = false;  // a hill of the evening would hide half of the valley behind it
        s.taa = true;
        s.renderScale = 1.0f;
        const_cast<ecs::Registry&>(scene.registry()).each<EnvironmentComponent>([&](ecs::EntityId, const EnvironmentComponent& e) { if (e.timeOfDayEnabled) s.timeOverride = 11.0f; });  // a map of the day
        return s;
    }

    bool MapMaker::ready(const render::WorldRenderStats& stats)
    {
        ++m_waited;
        const bool waits = (stats.terrain.active && stats.terrain.loading > 0) || (stats.terrainVt.active && stats.terrainVt.missing > 0) || (stats.biomes.active && stats.biomes.missing > 0);
        m_calm = waits ? 0 : m_calm + 1;
        return (m_waited >= kLeast && m_calm >= kCalm) || m_waited >= kMost;
    }

    bool MapMaker::take(Scene& scene, const u8* rgba, u64 rowPitch)
    {
        const u32 x0 = m_piece % m_across * m_inner, y0 = m_piece / m_across * m_inner, x1 = (std::min)(x0 + m_inner, m_width), y1 = (std::min)(y0 + m_inner, m_height);
        const u32 samples = std::clamp(static_cast<u32>(std::ceil(m_metres / m_fine - 0.01)), 1u, 32u);  // a side
        const f64 west = m_centre.x - m_settings.size.x * 0.5, north = m_centre.z + m_settings.size.z * 0.5, eye = m_middle.y + m_away;
        const f64 focal = kPiece * 0.5 / std::tan(static_cast<f64>(kHalfAngle));
        const auto texel = [&](i32 x, i32 y, u32 c) {
            return static_cast<f32>(rgba[static_cast<u64>(std::clamp(y, 0, static_cast<i32>(kPiece) - 1)) * rowPitch + static_cast<u64>(std::clamp(x, 0, static_cast<i32>(kPiece) - 1)) * 4 + c]);
        };
        for (u32 y = y0; y < y1; ++y)
            for (u32 x = x0; x < x1; ++x)
            {
                const f64 wx = west + (x + 0.5) * m_metres, wz = north - (y + 0.5) * m_metres;
                bool land = false;
                const f32 h = groundAt(scene, wx, wz, land);
                m_ground[static_cast<usize>(y) * m_width + x] = land ? h : -1e6f;
                const f64 k = focal / (std::max)(eye - h, 1.0);
                const f32 sx = static_cast<f32>(kPiece * 0.5 + (wx - m_middle.x) * k - 0.5), sy = static_cast<f32>(kPiece * 0.5 - (wz - m_middle.z) * k - 0.5);
                u8* out = &m_out[(static_cast<usize>(y) * m_width + x) * 4];
                const f32 wide = static_cast<f32>(m_metres * k);  // pixels of the piece in one of the map
                f32 sum[3]{};
                for (u32 j = 0; j < samples; ++j)
                    for (u32 i = 0; i < samples; ++i)
                    {
                        const f32 u = sx + ((static_cast<f32>(i) + 0.5f) / static_cast<f32>(samples) - 0.5f) * wide, v = sy + ((static_cast<f32>(j) + 0.5f) / static_cast<f32>(samples) - 0.5f) * wide;
                        const i32 ix = static_cast<i32>(std::floor(u)), iy = static_cast<i32>(std::floor(v));
                        const f32 fx = u - static_cast<f32>(ix), fy = v - static_cast<f32>(iy);
                        for (u32 c = 0; c < 3; ++c) sum[c] += (texel(ix, iy, c) * (1 - fx) + texel(ix + 1, iy, c) * fx) * (1 - fy) + (texel(ix, iy + 1, c) * (1 - fx) + texel(ix + 1, iy + 1, c) * fx) * fy;
                    }
                for (u32 c = 0; c < 3; ++c) out[c] = static_cast<u8>(std::lround(sum[c] / static_cast<f32>(samples * samples)));
            }
        if (++m_piece < pieces()) { place(scene); return false; }
        finish(scene);
        m_running = false;
        return true;
    }

    // Clear water seen from straight above shows only its bed; a map shows where it is.
    void MapMaker::tintWater(Scene& scene)
    {
        std::vector<f32> water(m_ground.size(), 0.0f);
        const f64 west = m_centre.x - m_settings.size.x * 0.5, north = m_centre.z + m_settings.size.z * 0.5;
        const auto stroke = [&](Vec4 a, Vec4 b) {  // x, z in pixels, w the half width
            const f32 most = (std::max)(a.w, b.w) + 1.0f, dx = b.x - a.x, dz = b.z - a.z, l2 = (std::max)(dx * dx + dz * dz, 1e-6f);
            const i32 x0 = (std::max)(static_cast<i32>((std::min)(a.x, b.x) - most), 0), x1 = (std::min)(static_cast<i32>((std::max)(a.x, b.x) + most), static_cast<i32>(m_width) - 1);
            const i32 y0 = (std::max)(static_cast<i32>((std::min)(a.z, b.z) - most), 0), y1 = (std::min)(static_cast<i32>((std::max)(a.z, b.z) + most), static_cast<i32>(m_height) - 1);
            for (i32 y = y0; y <= y1; ++y)
                for (i32 x = x0; x <= x1; ++x)
                {
                    const f32 px = static_cast<f32>(x) + 0.5f, py = static_cast<f32>(y) + 0.5f, t = std::clamp(((px - a.x) * dx + (py - a.z) * dz) / l2, 0.0f, 1.0f);
                    const f32 d = std::hypot(px - a.x - dx * t, py - a.z - dz * t), w = a.w + (b.w - a.w) * t;
                    f32& q = water[static_cast<usize>(y) * m_width + static_cast<usize>(x)];
                    q = (std::max)(q, std::clamp(w - d + 0.5f, 0.0f, 1.0f));
                }
        };
        const auto along = [&](ecs::EntityId e) {
            std::vector<Vec4> knots, points;
            waterCurve(scene, e, DVec3{ west, 0.0, north }, knots, points);
            for (Vec4& p : points) p = { p.x / m_metres, p.y, -p.z / m_metres, (std::max)(p.w / m_metres, 0.75f) };  // a brook is still a line
            if (points.size() == 1) stroke(points[0], points[0]);
            for (usize i = 1; i < points.size(); ++i) stroke(points[i - 1], points[i]);
        };
        auto& reg = scene.registry();
        std::vector<ecs::EntityId> all;
        if (m_settings.size.y <= 0.0f)
        {
            reg.each<RiverComponent>([&](ecs::EntityId e, RiverComponent&) { all.push_back(e); });
            reg.each<LakeComponent>([&](ecs::EntityId e, LakeComponent&) { all.push_back(e); });
        }
        for (const ecs::EntityId e : all) along(e);
        reg.each<OceanComponent>([&](ecs::EntityId, const OceanComponent& o) {
            if (m_settings.size.y > 0.0f) return;
            for (usize i = 0; i < water.size(); ++i) water[i] = (std::max)(water[i], std::clamp((o.seaLevel - m_ground[i]) * 2.0f, 0.0f, 1.0f));
        });
        const f32 tone[3] = { 58.0f, 112.0f, 134.0f };
        for (usize i = 0; i < water.size(); ++i)
            for (u32 c = 0; c < 3; ++c)
                if (water[i] > 0.0f) m_out[i * 4 + c] = static_cast<u8>(static_cast<f32>(m_out[i * 4 + c]) * (1.0f - 0.8f * water[i]) + tone[c] * 0.8f * water[i]);
    }

    void MapMaker::finish(Scene& scene)
    {
        // As bright as a map should be, whatever light the level has.
        f64 sum = 0.0;
        const usize count = static_cast<usize>(m_width) * m_height;
        for (usize i = 0; i < count; ++i) sum += 0.2126 * m_out[i * 4] + 0.7152 * m_out[i * 4 + 1] + 0.0722 * m_out[i * 4 + 2];
        const f64 mean = std::clamp(sum / static_cast<f64>(count) / 255.0, 0.01, 0.99);
        const f64 power = std::clamp(std::log(0.42) / std::log(mean), 0.45, 1.8);
        u8 table[256];
        for (u32 i = 0; i < 256; ++i) { const f64 v = std::pow(i / 255.0, power); table[i] = static_cast<u8>(std::lround((v + 0.16 * std::pow(1.0 - v, 5.0)) * 255.0)); }  // dark slopes lifted
        for (usize i = 0; i < count; ++i) for (u32 c = 0; c < 3; ++c) m_out[i * 4 + c] = table[m_out[i * 4 + c]];

        tintWater(scene);
        const f32 step = m_settings.heightLines;
        if (step <= 0.0f) return;
        for (u32 y = 0; y + 1 < m_height; ++y)
            for (u32 x = 0; x + 1 < m_width; ++x)
            {
                const f32 a = m_ground[static_cast<usize>(y) * m_width + x], b = m_ground[static_cast<usize>(y) * m_width + x + 1], c = m_ground[static_cast<usize>(y + 1) * m_width + x];
                if (a < -1e5f || b < -1e5f || c < -1e5f) continue;
                const f32 slope = (std::max)(std::sqrt((b - a) * (b - a) + (c - a) * (c - a)), 1e-4f);  // m from a pixel to the next
                if (slope * 5.0f > step) continue;  // too steep: the lines would be one dark patch
                const f32 line = std::round(a / step), off = std::abs(a - line * step) / slope;
                const bool strong = static_cast<i32>(line) % 5 == 0;
                const f32 dark = std::clamp((strong ? 1.3f : 0.9f) - off, 0.0f, 1.0f) * (strong ? 0.5f : 0.28f);
                if (dark <= 0.0f) continue;
                u8* p = &m_out[(static_cast<usize>(y) * m_width + x) * 4];
                const f32 ink[3] = { 60.0f, 38.0f, 20.0f };
                for (u32 q = 0; q < 3; ++q) p[q] = static_cast<u8>(static_cast<f32>(p[q]) * (1 - dark) + ink[q] * dark);
            }
    }
}

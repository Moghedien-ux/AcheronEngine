#include "NavAvoid.h"
#include <algorithm>
#include <cmath>

namespace acheron::world::nav
{
    bool avoid(const Vec3& to, const Vec3& velocity, const Vec3& otherVelocity, f32 radius, f32 seconds, f32 share, HalfPlane& out)
    {
        const f32 vx = velocity.x - otherVelocity.x, vz = velocity.z - otherVelocity.z;
        const f32 d2 = to.x * to.x + to.z * to.z, r2 = radius * radius;
        f32 nx = 0, nz = 0, away = 0;  // the way out of the forbidden cone, and how far (below 0: already outside)
        const auto fromDisc = [&](f32 time) {
            const f32 wx = vx - to.x / time, wz = vz - to.z / time, w = std::sqrt(wx * wx + wz * wz);
            if (w < 1e-5f)  // exactly in the middle: straight back
            {
                const f32 d = std::sqrt(d2);
                nx = d > 1e-5f ? -to.x / d : 1.0f;
                nz = d > 1e-5f ? -to.z / d : 0.0f;
            }
            else { nx = wx / w; nz = wz / w; }
            away = radius / time - w;
        };
        if (d2 <= r2) fromDisc(0.25f);  // touching: apart within a quarter second
        else
        {
            const f32 wx = vx - to.x / seconds, wz = vz - to.z / seconds, along = wx * to.x + wz * to.z;
            if (along < 0.0f && along * along > r2 * (wx * wx + wz * wz)) fromDisc(seconds);
            else
            {
                // The nearer side of the cone that starts in the origin and touches the disc.
                const f32 leg = std::sqrt(d2 - r2);
                f32 dx, dz;
                if (to.x * wz - to.z * wx > 0.0f) { dx = (to.x * leg - to.z * radius) / d2; dz = (to.x * radius + to.z * leg) / d2; }
                else { dx = -(to.x * leg + to.z * radius) / d2; dz = -(to.z * leg - to.x * radius) / d2; }
                nx = -dz;
                nz = dx;
                away = -(vx * nx + vz * nz);
            }
        }
        if (!std::isfinite(nx + nz + away)) return false;
        out = { nx, nz, nx * velocity.x + nz * velocity.z + away * share };
        return true;
    }

    namespace
    {
        constexpr f32 kEps = 1e-4f;

        // On the edge of plane i, inside planes 0 .. i-1 and the speed limit: the place nearest to `wanted`, or farthest along it.
        bool onEdge(const std::vector<HalfPlane>& p, usize i, f32 maxSpeed, f32 wx, f32 wz, bool farthest, f32& vx, f32& vz)
        {
            const HalfPlane& h = p[i];
            const f32 rest = maxSpeed * maxSpeed - h.b * h.b;
            if (rest < 0.0f) return false;
            const f32 dx = h.nz, dz = -h.nx, px = h.nx * h.b, pz = h.nz * h.b;
            f32 lo = -std::sqrt(rest), hi = -lo;
            for (usize j = 0; j < i; ++j)
            {
                const f32 slope = p[j].nx * dx + p[j].nz * dz, need = p[j].b - (p[j].nx * px + p[j].nz * pz);
                if (std::abs(slope) < 1e-6f) { if (need > kEps) return false; continue; }
                if (slope > 0.0f) lo = (std::max)(lo, need / slope);
                else hi = (std::min)(hi, need / slope);
                if (lo > hi) return false;
            }
            const f32 t = farthest ? (dx * wx + dz * wz > 0.0f ? hi : lo) : std::clamp(dx * wx + dz * wz, lo, hi);
            vx = px + dx * t;
            vz = pz + dz * t;
            return true;
        }

        // Returns the first plane that cannot be kept (planes.size() = all are).
        usize solve(const std::vector<HalfPlane>& p, f32 maxSpeed, f32 wx, f32 wz, bool farthest, f32& vx, f32& vz)
        {
            const f32 l = std::sqrt(wx * wx + wz * wz);
            const f32 s = farthest ? maxSpeed / (std::max)(l, 1e-6f) : (l > maxSpeed ? maxSpeed / l : 1.0f);
            vx = wx * s;
            vz = wz * s;
            for (usize i = 0; i < p.size(); ++i)
            {
                if (p[i].nx * vx + p[i].nz * vz >= p[i].b - kEps) continue;
                const f32 ox = vx, oz = vz;
                if (!onEdge(p, i, maxSpeed, wx, wz, farthest, vx, vz)) { vx = ox; vz = oz; return i; }
            }
            return p.size();
        }
    }

    Vec3 chooseVelocity(const Vec3& wanted, f32 maxSpeed, const std::vector<HalfPlane>& planes, usize hard)
    {
        f32 vx = 0, vz = 0;
        const usize failed = solve(planes, maxSpeed, wanted.x, wanted.z, false, vx, vz);
        if (failed == planes.size()) return { vx, 0.0f, vz };

        // Not all can be kept: make the largest breach as small as it gets, plane by plane.
        static thread_local std::vector<HalfPlane> between;
        f32 breach = 0.0f;
        for (usize i = (std::max)(failed, hard); i < planes.size(); ++i)
        {
            const HalfPlane& h = planes[i];
            if (h.b - (h.nx * vx + h.nz * vz) <= breach + kEps) continue;
            between.assign(planes.begin(), planes.begin() + static_cast<std::ptrdiff_t>(hard));
            for (usize j = hard; j < i; ++j)
            {
                // Where plane j is broken no more than plane i.
                const f32 nx = planes[j].nx - h.nx, nz = planes[j].nz - h.nz, l = std::sqrt(nx * nx + nz * nz);
                if (l < 1e-5f) continue;
                between.push_back({ nx / l, nz / l, (planes[j].b - h.b) / l });
            }
            const f32 ox = vx, oz = vz;
            if (solve(between, maxSpeed, h.nx, h.nz, true, vx, vz) != between.size()) { vx = ox; vz = oz; }
            breach = (std::max)(h.b - (h.nx * vx + h.nz * vz), 0.0f);
        }
        return { vx, 0.0f, vz };
    }
}

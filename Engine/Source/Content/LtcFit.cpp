// T9.9: Linearly Transformed Cosines for the engine's GGX lobe. Method: Heitz, Dupuy, Hill and Neubelt,
// "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines" (SIGGRAPH 2016); sphere horizon table:
// Hill and Heitz, "Real-Time Area Lighting: a Journey from Research to Production" (SIGGRAPH Advances 2016).
// Written from the papers. Runs offline only.
#include <Acheron/Content/LtcFit.h>
#include <Acheron/Core/Logger.h>
#include <DirectXPackedVector.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

namespace acheron::content
{
    namespace
    {
#include "LtcTables.inl"

        constexpr f64 kPi = 3.14159265358979323846;
        constexpr u32 kSamples = 32;  // per axis and sampling strategy

        struct V3 { f64 x{ 0 }, y{ 0 }, z{ 0 }; };
        V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
        V3 operator*(V3 a, f64 s) { return { a.x * s, a.y * s, a.z * s }; }
        f64 dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
        V3 cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
        V3 normalize(V3 a) { return a * (1.0 / std::sqrt((std::max)(dot(a, a), 1e-300))); }

        // D * V * n.l of the shader's lobe, and the pdf of sampleGgx.
        f64 ggx(V3 v, V3 l, f64 alpha, f64& pdf)
        {
            pdf = 0.0;
            if (l.z <= 0.0) return 0.0;
            const V3 h = normalize(v + l);
            const f64 a2 = alpha * alpha, d = h.z * h.z * (a2 - 1.0) + 1.0;
            const f64 D = a2 / (kPi * d * d);
            const f64 vis = 0.5 / (l.z * std::sqrt(v.z * v.z * (1.0 - a2) + a2) + v.z * std::sqrt(l.z * l.z * (1.0 - a2) + a2));
            pdf = D * h.z / (4.0 * (std::max)(dot(v, h), 1e-12));
            return D * vis * l.z;
        }

        V3 sampleGgx(V3 v, f64 alpha, f64 u1, f64 u2)
        {
            const f64 phi = 2.0 * kPi * u1, r = alpha * std::sqrt(u2 / (1.0 - u2));
            const V3 h = normalize({ r * std::cos(phi), r * std::sin(phi), 1.0 });
            return h * (2.0 * dot(v, h)) + v * -1.0;
        }

        // Clamped cosine under M = [X Y Z] * [m11 0 m13; 0 m22 0; 0 0 1].
        struct Lobe
        {
            f64 m11{ 1 }, m22{ 1 }, m13{ 0 }, amplitude{ 1 };
            V3 X{ 1, 0, 0 }, Y{ 0, 1, 0 }, Z{ 0, 0, 1 };

            [[nodiscard]] V3 forward(V3 c) const { return X * (m11 * c.x + m13 * c.z) + Y * (m22 * c.y) + Z * c.z; }
            [[nodiscard]] V3 backward(V3 w) const
            {
                const f64 z = dot(Z, w);
                return { (dot(X, w) - m13 * z) / m11, dot(Y, w) / m22, z };
            }
            [[nodiscard]] f64 pdf(V3 w) const
            {
                const V3 o = backward(w);
                if (o.z <= 0.0) return 0.0;
                const f64 l2 = dot(o, o);
                return o.z / (kPi * l2 * l2 * std::abs(m11 * m22));  // cos / pi * |det M^-1| / length^3
            }
            [[nodiscard]] V3 sample(f64 u1, f64 u2) const
            {
                const f64 r = std::sqrt(u1), phi = 2.0 * kPi * u2;
                return normalize(forward({ r * std::cos(phi), r * std::sin(phi), std::sqrt(1.0 - u1) }));
            }
        };

        // Cubed difference of the two lobes, both sampled (balance heuristic).
        f64 fitError(const Lobe& lobe, V3 v, f64 alpha)
        {
            f64 error = 0.0;
            const auto add = [&](V3 l) {
                f64 pdfB;
                const f64 b = ggx(v, l, alpha, pdfB), pdfL = lobe.pdf(l);
                const f64 d = std::abs(b - lobe.amplitude * pdfL);
                if (pdfB + pdfL > 0.0) error += d * d * d / (pdfB + pdfL);
            };
            for (u32 j = 0; j < kSamples; ++j)
                for (u32 i = 0; i < kSamples; ++i)
                {
                    const f64 u1 = (i + 0.5) / kSamples, u2 = (j + 0.5) / kSamples;
                    add(lobe.sample(u1, u2));
                    add(sampleGgx(v, alpha, u1, u2));
                }
            return error / (kSamples * kSamples);
        }

        // Downhill simplex (Nelder and Mead 1965).
        template<u32 N, typename F>
        std::array<f64, N> minimize(const std::array<f64, N>& start, f64 step, F&& f)
        {
            using P = std::array<f64, N>;
            std::array<P, N + 1> p;
            std::array<f64, N + 1> e;
            for (u32 i = 0; i <= N; ++i)
            {
                p[i] = start;
                if (i > 0) p[i][i - 1] += step;
                e[i] = f(p[i]);
            }
            for (u32 iteration = 0; iteration < 120; ++iteration)
            {
                for (u32 i = 1; i <= N; ++i)
                    for (u32 j = i; j > 0 && e[j] < e[j - 1]; --j) { std::swap(e[j], e[j - 1]); std::swap(p[j], p[j - 1]); }
                if (std::abs(e[N] - e[0]) <= 1e-5 * (std::abs(e[N]) + std::abs(e[0])) + 1e-30) break;
                P centre{};
                for (u32 i = 0; i < N; ++i)
                    for (u32 k = 0; k < N; ++k) centre[k] += p[i][k] / N;
                const auto along = [&](f64 t) { P r; for (u32 k = 0; k < N; ++k) r[k] = centre[k] + t * (p[N][k] - centre[k]); return r; };
                const P r = along(-1.0);
                const f64 er = f(r);
                if (er < e[0])
                {
                    const P x = along(-2.0);
                    const f64 ex = f(x);
                    p[N] = ex < er ? x : r;
                    e[N] = (std::min)(ex, er);
                    continue;
                }
                if (er < e[N - 1]) { p[N] = r; e[N] = er; continue; }
                const P c = along(er < e[N] ? -0.5 : 0.5);
                const f64 ec = f(c);
                if (ec < (std::min)(er, e[N])) { p[N] = c; e[N] = ec; continue; }
                for (u32 i = 1; i <= N; ++i)
                {
                    for (u32 k = 0; k < N; ++k) p[i][k] = 0.5 * (p[i][k] + p[0][k]);
                    e[i] = f(p[i]);
                }
            }
            u32 best = 0;
            for (u32 i = 1; i <= N; ++i) if (e[i] < e[best]) best = i;
            return p[best];
        }

        struct Moments { f64 albedo{ 0 }, fresnel{ 0 }; V3 direction{}; };
        Moments moments(V3 v, f64 alpha, u32 n)
        {
            Moments m;
            for (u32 j = 0; j < n; ++j)
                for (u32 i = 0; i < n; ++i)
                {
                    const V3 l = sampleGgx(v, alpha, (i + 0.5) / n, (j + 0.5) / n);
                    f64 pdf;
                    const f64 b = ggx(v, l, alpha, pdf);
                    if (pdf <= 0.0) continue;
                    const f64 w = b / pdf / (f64(n) * n);
                    m.albedo += w;
                    m.fresnel += w * std::pow(1.0 - (std::max)(dot(v, normalize(v + l)), 0.0), 5.0);
                    m.direction = m.direction + l * w;
                }
            m.direction.y = 0.0;
            m.direction = normalize(m.direction);
            return m;
        }

        f64 alphaOf(u32 r) { const f64 x = f64(r) / (kLtcSize - 1); return (std::max)(x * x, 1e-4); }
        V3 viewOf(u32 t)
        {
            const f64 x = f64(t) / (kLtcSize - 1), c = (std::max)(1.0 - x * x, 1e-3);
            return { std::sqrt(1.0 - c * c), 0.0, c };
        }

        Lobe fitCell(u32 r, u32 t, const Lobe& start)
        {
            const V3 v = viewOf(t);
            const f64 alpha = alphaOf(r);
            const Moments m = moments(v, alpha, 64);
            Lobe lobe = start;
            lobe.amplitude = m.albedo;
            if (t == 0)
            {
                lobe.X = { 1, 0, 0 }; lobe.Y = { 0, 1, 0 }; lobe.Z = { 0, 0, 1 };
                lobe.m13 = 0.0;
                const auto apply = [&](const std::array<f64, 1>& p) { lobe.m11 = lobe.m22 = (std::max)(p[0], 1e-6); };
                apply(minimize<1>({ start.m11 }, 0.05 * start.m11, [&](const std::array<f64, 1>& p) { apply(p); return fitError(lobe, v, alpha); }));
                return lobe;
            }
            lobe.Z = m.direction;
            lobe.X = { m.direction.z, 0.0, -m.direction.x };
            lobe.Y = { 0, 1, 0 };
            const auto apply = [&](const std::array<f64, 3>& p) { lobe.m11 = (std::max)(p[0], 1e-6); lobe.m22 = (std::max)(p[1], 1e-6); lobe.m13 = p[2]; };
            apply(minimize<3>({ start.m11, start.m22, start.m13 }, 0.05 * start.m11, [&](const std::array<f64, 3>& p) { apply(p); return fitError(lobe, v, alpha); }));
            return lobe;
        }

        // Share of a sphere light's form factor that is left once the horizon cuts it. z = cosine of its centre,
        // len = its unclipped form factor (sin^2 of the half angle). Integrated ring by ring around the centre.
        f64 horizonShare(f64 z, f64 len)
        {
            len = std::clamp(len, 1e-5, 1.0);
            const f64 sigma = std::asin(std::sqrt(len)), s = std::sqrt((std::max)(1.0 - z * z, 0.0));
            constexpr u32 rings = 512;
            f64 sum = 0.0;
            for (u32 i = 0; i < rings; ++i)
            {
                const f64 theta = sigma * (i + 0.5) / rings, p = std::cos(theta) * z, q = std::sin(theta) * s;
                f64 ring = 0.0;
                if (p >= q) ring = 2.0 * kPi * p;
                else if (p > -q) { const f64 phi = std::acos(-p / q); ring = 2.0 * (p * phi + q * std::sin(phi)); }
                sum += ring * std::sin(theta);
            }
            return sum * sigma / rings / (kPi * len);
        }
    }

    std::span<const u16> ltcMatrixTable() { return kLtcMatrix; }
    std::span<const u16> ltcMagnitudeTable() { return kLtcMagnitude; }

    std::array<f32, 2> ltcMagnitude(f32 cosTheta, f32 alpha)
    {
        const f64 c = (std::max)(f64(cosTheta), 1e-3);
        const Moments m = moments({ std::sqrt(1.0 - c * c), 0.0, c }, alpha, 64);
        return { static_cast<f32>(m.albedo), static_cast<f32>(m.fresnel) };
    }

    bool cookLtcTables(const std::string& file)
    {
        constexpr u32 N = kLtcSize;
        std::vector<Lobe> lobes(N * N);
        // Rough to smooth at normal incidence, then each roughness from there to grazing: every fit starts at its neighbour's.
        Lobe start;
        for (u32 r = N; r-- > 0;) lobes[r] = start = fitCell(r, 0, start);
        std::atomic<u32> next{ 0 };
        std::vector<std::thread> threads;
        for (u32 i = 0; i < (std::max)(std::thread::hardware_concurrency(), 2u) - 1; ++i)
            threads.emplace_back([&] {
                for (u32 r; (r = next.fetch_add(1)) < N;)
                    for (u32 t = 1; t < N; ++t) lobes[t * N + r] = fitCell(r, t, lobes[(t - 1) * N + r]);
            });
        for (std::thread& t : threads) t.join();

        FILE* f = nullptr;
        if (fopen_s(&f, file.c_str(), "wb") != 0 || !f)
        {
            ACH_LOG_ERROR("Cooker", "Cannot write '{}'", file);
            return false;
        }
        const auto table = [&](const char* name, auto&& texel) {
            fprintf(f, "constexpr u16 %s[%u] = {\n", name, N * N * 4);
            for (u32 t = 0; t < N; ++t)
                for (u32 r = 0; r < N; ++r)
                {
                    const std::array<f64, 4> v = texel(r, t);
                    for (const f64 x : v) fprintf(f, "%u,", static_cast<u32>(DirectX::PackedVector::XMConvertFloatToHalf(static_cast<f32>(x))));
                    if (r % 8 == 7) fputc('\n', f);
                }
            fprintf(f, "};\n");
        };
        fprintf(f, "// Generated by `AcheronStudio --cook-ltc` (Engine/Source/Content/LtcFit.cpp). Do not edit.\n"
                   "// RGBA16F, %ux%u, u = roughness, v = sqrt(1 - n.v).\n", N, N);
        fprintf(f, "// Inverse LTC matrix over its centre element: x' = a x + b z, y' = y, z' = c x + d z.\n");
        table("kLtcMatrix", [&](u32 r, u32 t) -> std::array<f64, 4> {
            // Rows of M^-1 = [m11 0 m13; 0 m22 0; 0 0 1]^-1 * [X Y Z]^T, times m22.
            const Lobe& l = lobes[t * N + r];
            const f64 k = l.m22, i = 1.0 / l.m11;
            return { k * i * (l.X.x - l.m13 * l.Z.x), k * i * (l.X.z - l.m13 * l.Z.z), k * l.Z.x, k * l.Z.z };
        });
        fprintf(f, "// x = albedo at F = 1, y = albedo weighted by (1 - v.h)^5, w = horizon share of a sphere light (u = cosine * 0.5 + 0.5, v = form factor).\n");
        table("kLtcMagnitude", [&](u32 r, u32 t) -> std::array<f64, 4> {
            const Moments m = moments(viewOf(t), alphaOf(r), 128);
            return { m.albedo, m.fresnel, 0.0, horizonShare(2.0 * r / (N - 1) - 1.0, f64(t) / (N - 1)) };
        });
        fclose(f);
        ACH_LOG_INFO("Cooker", "LTC tables ({}x{}) written to '{}'", N, N, file);
        return true;
    }
}

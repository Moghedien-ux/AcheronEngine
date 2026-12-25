#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Fur.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numeric>
#include <thread>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        void inParallel(usize count, const std::function<void(usize)>& body)
        {
            std::atomic<usize> next{ 0 };
            const auto work = [&] { for (usize i; (i = next.fetch_add(1)) < count;) body(i); };
            std::vector<std::jthread> threads;
            for (u32 t = 1; t < std::clamp(std::thread::hardware_concurrency(), 1u, 16u); ++t) threads.emplace_back(work);
            work();
        }

        u32 mixBits(u32 h) { h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; return h ^ (h >> 16); }
        f32 chance01(u32 h) { return static_cast<f32>(mixBits(h) >> 8) * (1.0f / 16777216.0f); }

        u32 spread3(u32 v)  // 10 bits to every third
        {
            v = (v | v << 16) & 0x030000FFu; v = (v | v << 8) & 0x0300F00Fu; v = (v | v << 4) & 0x030C30C3u;
            return (v | v << 2) & 0x09249249u;
        }

        // Middle of the tuft a point belongs to: the nearest of one random point per grid cell.
        Vec3 tuft(const Vec3& p, f32 cell, u32 seed, u32& id)
        {
            const Vec3 q = p * (1.0f / cell);
            const i32 x = static_cast<i32>(std::floor(q.x)), y = static_cast<i32>(std::floor(q.y)), z = static_cast<i32>(std::floor(q.z));
            f32 best = 1e9f; Vec3 at = q;
            for (i32 k = z - 1; k <= z + 1; ++k)
                for (i32 j = y - 1; j <= y + 1; ++j)
                    for (i32 i = x - 1; i <= x + 1; ++i)
                    {
                        const u32 h = mixBits(static_cast<u32>(i) * 73856093u ^ static_cast<u32>(j) * 19349663u ^ static_cast<u32>(k) * 83492791u ^ seed);
                        const Vec3 c{ static_cast<f32>(i) + static_cast<f32>(h & 1023u) / 1024.0f, static_cast<f32>(j) + static_cast<f32>(h >> 10 & 1023u) / 1024.0f, static_cast<f32>(k) + static_cast<f32>(h >> 20 & 1023u) / 1024.0f };
                        if (const f32 d = (c - q).lengthSq(); d < best) { best = d; at = c; id = h; }
                    }
            return at * cell;
        }

        u32 snorm(f32 v, u32 bits)  // -1..1
        {
            const f32 top = static_cast<f32>((1u << (bits - 1)) - 1u);
            return static_cast<u32>(std::lround(std::clamp(v, -1.0f, 1.0f) * top) + static_cast<i64>(top));
        }
        u32 unorm(f32 v, u32 bits) { return static_cast<u32>(std::lround(std::clamp(v, 0.0f, 1.0f) * static_cast<f32>((1u << bits) - 1u))); }
    }

    std::vector<FurStrand> growFur(std::span<const Vertex> vertices, std::span<const u32> indices, u32 count, const FurStyle& style)
    {
        const u32 triangles = static_cast<u32>(indices.size() / 3);
        if (triangles == 0 || count == 0) return {};
        Vec3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
        for (const Vertex& v : vertices)
        {
            lo = { (std::min)(lo.x, v.position.x), (std::min)(lo.y, v.position.y), (std::min)(lo.z, v.position.z) };
            hi = { (std::max)(hi.x, v.position.x), (std::max)(hi.y, v.position.y), (std::max)(hi.z, v.position.z) };
        }
        const f32 scale = 1023.0f / (std::max)({ hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1e-6f });

        // Weight of each triangle and the order in which strands walk over them: along a Morton curve, so that a chunk is a patch.
        std::vector<f32> weight(triangles);
        std::vector<std::pair<u32, u32>> order(triangles);
        constexpr usize kBatch = 2048;
        inParallel((triangles + kBatch - 1) / kBatch, [&](usize b) {
            for (u32 t = static_cast<u32>(b * kBatch); t < (std::min)(triangles, static_cast<u32>((b + 1) * kBatch)); ++t)
            {
                const Vertex &a = vertices[indices[t * 3]], &c = vertices[indices[t * 3 + 1]], &d = vertices[indices[t * 3 + 2]];
                const Vec3 mid = (a.position + c.position + d.position) * (1.0f / 3.0f), n = a.normal + c.normal + d.normal;
                const FurPoint f = style(mid, n.lengthSq() > 1e-12f ? n.normalized() : Vec3{ 0, 1, 0 }, 0.5f);
                weight[t] = f.length < 0.0008f ? 0.0f : Vec3::cross(c.position - a.position, d.position - a.position).length() * 0.5f * std::clamp(f.density, 0.0f, 1.0f);
                const Vec3 q = (mid - lo) * scale;
                order[t] = { spread3(static_cast<u32>(q.x)) | spread3(static_cast<u32>(q.y)) << 1 | spread3(static_cast<u32>(q.z)) << 2, t };
            }
        });
        std::sort(order.begin(), order.end());
        std::vector<f64> upTo(triangles);
        f64 total = 0.0;
        for (u32 k = 0; k < triangles; ++k) upTo[k] = total += weight[order[k].second];
        if (total <= 0.0) return {};

        const u32 chunks = (std::max)(count / kFurChunk, 1u);
        std::vector<FurStrand> out(static_cast<usize>(chunks) * kFurChunk);
        inParallel(chunks, [&](usize c) {
            // An even spread of the first n of 64: bit reversal of the place along the curve.
            for (u32 r = 0; r < kFurChunk; ++r)
            {
                u32 place = 0;
                for (u32 b = 0; b < 6; ++b) place |= (r >> b & 1u) << (5 - b);
                const u32 seed = mixBits(static_cast<u32>(c) * kFurChunk + r + 1u);
                const f64 at = total * (static_cast<f64>(c * kFurChunk + place) + chance01(seed)) / static_cast<f64>(out.size());
                const usize k = (std::min)(static_cast<usize>(std::upper_bound(upTo.begin(), upTo.end(), at) - upTo.begin()), upTo.size() - 1);
                const u32 t = order[k].second;
                const Vertex &v0 = vertices[indices[t * 3]], &v1 = vertices[indices[t * 3 + 1]], &v2 = vertices[indices[t * 3 + 2]];
                f32 u = chance01(seed ^ 0x51f3a1u), v = chance01(seed ^ 0x9e3779u);
                if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
                const f32 w = 1.0f - u - v;
                const Vec3 p = v0.position * w + v1.position * u + v2.position * v;
                const Vec3 n = (v0.normal * w + v1.normal * u + v2.normal * v).normalized();
                const Vec3 t3 = v0.tangent.xyz() * w + v1.tangent.xyz() * u + v2.tangent.xyz() * v;
                const Vec3 tangent = (t3 - n * Vec3::dot(n, t3)).normalized(), bitangent = Vec3::cross(n, tangent);  // as FurRoot (Fur.hlsli)
                const f32 luck = chance01(seed ^ 0x2545f4u);
                const FurPoint f = style(p, n, luck);
                Vec3 d = f.direction.lengthSq() > 1e-12f ? f.direction.normalized() : n;
                if (Vec3::dot(d, n) < 0.0f) d = (d - n * (Vec3::dot(d, n) - 0.02f)).normalized();
                u32 idA = 0, idB = 0;
                const Vec3 pull = (tuft(p, 0.0065f, 11u, idA) - p) * 0.62f + (tuft(p, 0.021f, 12u, idB) - p) * 0.22f;
                FurStrand& s = out[c * kFurChunk + r];
                s.triangle = t;
                s.bary     = unorm(u, 16) | unorm(v, 16) << 16;
                s.shape    = snorm(Vec3::dot(d, tangent), 10) | snorm(Vec3::dot(d, bitangent), 10) << 10 | unorm(f.length / kFurMaxLength, 12) << 20;
                s.look     = unorm(std::sqrt((std::max)(f.color.x, 0.0f)), 8) | unorm(std::sqrt((std::max)(f.color.y, 0.0f)), 8) << 8 | unorm(std::sqrt((std::max)(f.color.z, 0.0f)), 8) << 16 | (seed >> 24) << 24;
                s.clump    = snorm(Vec3::dot(pull, tangent) / kFurClumpRange, 12) | snorm(Vec3::dot(pull, bitangent) / kFurClumpRange, 12) << 12 | (idA >> 24) << 24;
            }
        });
        return out;
    }

    std::vector<FurCoatVertex> furCoat(std::span<const Vertex> vertices, const FurStyle& style)
    {
        std::vector<FurCoatVertex> out(vertices.size());
        constexpr usize kBatch = 2048;
        inParallel((vertices.size() + kBatch - 1) / kBatch, [&](usize b) {
            for (usize i = b * kBatch; i < (std::min)(vertices.size(), (b + 1) * kBatch); ++i)
            {
                const Vertex& v = vertices[i];
                const Vec3 n = v.normal.lengthSq() > 1e-12f ? v.normal.normalized() : Vec3{ 0, 1, 0 };
                FurPoint mean{ 0.0f, 0.0f, {}, {} };
                for (const f32 luck : { 0.25f, 0.75f })
                {
                    const FurPoint f = style(v.position, n, luck);
                    mean.density += 0.5f * std::clamp(f.density, 0.0f, 1.0f);
                    mean.length  += 0.5f * f.length;
                    mean.color    = mean.color + f.color * 0.5f;
                    mean.direction = mean.direction + (f.direction.lengthSq() > 1e-12f ? f.direction.normalized() : n);
                }
                Vec3 d = mean.direction.lengthSq() > 1e-12f ? mean.direction.normalized() : n;
                if (Vec3::dot(d, n) < 0.0f) d = (d - n * (Vec3::dot(d, n) - 0.02f)).normalized();
                const Vec3 t3 = v.tangent.xyz(), across = t3 - n * Vec3::dot(n, t3);
                const Vec3 tangent = across.lengthSq() > 1e-12f ? across.normalized() : Vec3{}, bitangent = Vec3::cross(n, tangent);
                if (mean.length < 0.0008f) mean.density = 0.0f;
                const auto root = [](f32 c) { return unorm(std::sqrt((std::max)(c, 0.0f)), 8); };
                out[i].look  = root(mean.color.x) | root(mean.color.y) << 8 | root(mean.color.z) << 16 | unorm(mean.density, 8) << 24;
                out[i].shape = snorm(Vec3::dot(d, tangent), 10) | snorm(Vec3::dot(d, bitangent), 10) << 10 | unorm(mean.length / kFurMaxLength, 12) << 20;
            }
        });
        return out;
    }

    f32 furArea(std::span<const Vertex> vertices, std::span<const u32> indices, std::span<const FurCoatVertex> coat)
    {
        f64 sum = 0.0;
        for (usize i = 0; i + 2 < indices.size(); i += 3)
        {
            const Vec3 &a = vertices[indices[i]].position, &b = vertices[indices[i + 1]].position, &c = vertices[indices[i + 2]].position;
            const u32 density = (coat[indices[i]].look >> 24) + (coat[indices[i + 1]].look >> 24) + (coat[indices[i + 2]].look >> 24);
            sum += static_cast<f64>(Vec3::cross(b - a, c - a).length()) * density;
        }
        return static_cast<f32>(sum * (0.5 / 765.0));
    }

    std::vector<u32> linkFur(std::span<const Vertex> vertices, std::span<const u32> indices, std::span<const FurStrand> strands)
    {
        const u32 guides = static_cast<u32>((std::min)(strands.size() / kFurChunk, usize{ 65536 }));
        std::vector<u32> out(strands.size() * 2, 0u);
        if (guides == 0) return out;
        struct Root { Vec3 p, n; };
        const auto rootOf = [&](const FurStrand& s) {
            const Vertex &a = vertices[indices[s.triangle * 3]], &b = vertices[indices[s.triangle * 3 + 1]], &c = vertices[indices[s.triangle * 3 + 2]];
            const f32 u = static_cast<f32>(s.bary & 0xFFFFu) / 65535.0f, v = static_cast<f32>(s.bary >> 16) / 65535.0f, w = 1.0f - u - v;
            return Root{ a.position * w + b.position * u + c.position * v, (a.normal * w + b.normal * u + c.normal * v).normalized() };
        };
        std::vector<Root> roots(guides);
        for (u32 g = 0; g < guides; ++g) roots[g] = rootOf(strands[usize{ g } * kFurChunk]);

        // Cells as wide as guides are apart, more or less: the mean way from one chunk to the next along the curve.
        f32 apart = 0.0f;
        for (u32 g = 1; g < guides; ++g) apart += (std::min)((roots[g].p - roots[g - 1].p).length(), 0.1f);
        const f32 cell = std::clamp(guides > 1 ? 1.5f * apart / static_cast<f32>(guides - 1) : 0.1f, 0.002f, 0.5f);
        const auto key = [](i32 x, i32 y, i32 z) { return static_cast<u64>(x & 0x1FFFFF) | static_cast<u64>(y & 0x1FFFFF) << 21 | static_cast<u64>(z & 0x1FFFFF) << 42; };
        const auto at  = [cell](f32 v) { return static_cast<i32>(std::floor(v / cell)); };
        std::vector<std::pair<u64, u32>> cells(guides);
        for (u32 g = 0; g < guides; ++g) cells[g] = { key(at(roots[g].p.x), at(roots[g].p.y), at(roots[g].p.z)), g };
        std::sort(cells.begin(), cells.end());

        inParallel(strands.size() / kFurChunk, [&](usize c) {
            std::vector<u32> around;   // guides of the 27 cells around the strand; kept while strands stay in one cell
            i32 last[3]{ INT32_MAX, 0, 0 };
            for (u32 r = 0; r < kFurChunk; ++r)
            {
                const usize i = c * kFurChunk + r;
                const Root root = rootOf(strands[i]);
                const i32 x = at(root.p.x), y = at(root.p.y), z = at(root.p.z);
                if (x != last[0] || y != last[1] || z != last[2])
                {
                    around.clear();
                    for (i32 k = -1; k <= 1; ++k) for (i32 j = -1; j <= 1; ++j) for (i32 h = -1; h <= 1; ++h)
                    {
                        const u64 wanted = key(x + h, y + j, z + k);
                        for (auto it = std::lower_bound(cells.begin(), cells.end(), std::pair<u64, u32>{ wanted, 0u }); it != cells.end() && it->first == wanted; ++it) around.push_back(it->second);
                    }
                    last[0] = x; last[1] = y; last[2] = z;
                }
                // The four nearest whose skin faces the same way: not the other lip, not the other side of an ear.
                u32 id[4]{};
                f32 d[4]{ 1e9f, 1e9f, 1e9f, 1e9f };
                for (const u32 g : around)
                {
                    if (Vec3::dot(roots[g].n, root.n) < 0.3f) continue;
                    f32 dist = (roots[g].p - root.p).length();
                    u32 name = g;
                    for (u32 k = 0; k < 4; ++k) if (dist < d[k]) { std::swap(dist, d[k]); std::swap(name, id[k]); }
                }
                f32 w[3]{ 1.0f, 0.0f, 0.0f };
                if (d[0] > 1e8f) id[0] = id[1] = id[2] = static_cast<u32>((std::min)(c, usize{ guides - 1 }));   // alone: its own chunk
                else
                {
                    // Nothing is left of a guide's weight when a fourth one takes its place.
                    const f32 reach = (std::min)(d[3] < 1e8f ? d[3] : 1.5f * cell, 1.5f * cell);
                    f32 sum = 0.0f;
                    for (u32 k = 0; k < 3; ++k)
                    {
                        const f32 q = d[k] < 1e8f ? (std::max)(1.0f - d[k] / (std::max)(reach, 1e-6f), 0.0f) : 0.0f;
                        if (d[k] > 1e8f) id[k] = id[0];
                        sum += w[k] = q * q;
                    }
                    if (sum > 1e-8f) for (f32& q : w) q /= sum;
                    else { w[0] = 1.0f; w[1] = w[2] = 0.0f; }
                }
                const u32 second = unorm(w[1], 8), third = (std::min)(unorm(w[2], 8), 255u - second);
                out[i * 2]     = id[0] | id[1] << 16;
                out[i * 2 + 1] = id[2] | second << 16 | third << 24;
            }
        });
        return out;
    }

    std::vector<BodyCapsule> bodyCapsules(std::span<const Vertex> vertices, std::span<const SkinWeight> weights, f32 inside)
    {
        if (weights.size() != vertices.size()) return {};
        std::vector<std::vector<Vec3>> parts;      // by joint: the vertices it moves more than anything else does
        for (usize i = 0; i < vertices.size(); ++i)
            for (u32 k = 0; k < 4; ++k)
                if (weights[i].weights[k] > 0.5f && weights[i].joints[k] < 1024u)
                {
                    if (parts.size() <= weights[i].joints[k]) parts.resize(weights[i].joints[k] + 1);
                    parts[weights[i].joints[k]].push_back(vertices[i].position);
                }
        std::vector<BodyCapsule> out;
        for (u32 j = 0; j < parts.size(); ++j)
        {
            const std::vector<Vec3>& p = parts[j];
            if (p.size() < 24) continue;
            const f32 inv = 1.0f / static_cast<f32>(p.size());
            Vec3 mid{};
            for (const Vec3& q : p) mid += q * inv;
            f32 xx = 0, xy = 0, xz = 0, yy = 0, yz = 0, zz = 0;
            for (const Vec3& q : p)
            {
                const Vec3 d = q - mid;
                xx += d.x * d.x; xy += d.x * d.y; xz += d.x * d.z; yy += d.y * d.y; yz += d.y * d.z; zz += d.z * d.z;
            }
            // The longest way through it: power iteration on the covariance.
            Vec3 axis = xx > yy ? (xx > zz ? Vec3{ 1, 0.1f, 0.2f } : Vec3{ 0.1f, 0.2f, 1 }) : (yy > zz ? Vec3{ 0.1f, 1, 0.2f } : Vec3{ 0.1f, 0.2f, 1 });
            for (u32 k = 0; k < 24; ++k)
            {
                const Vec3 n{ xx * axis.x + xy * axis.y + xz * axis.z, xy * axis.x + yy * axis.y + yz * axis.z, xz * axis.x + yz * axis.y + zz * axis.z };
                if (n.lengthSq() < 1e-20f) break;
                axis = n.normalized();
            }
            axis = axis.normalized();
            std::vector<f32> along(p.size()), away(p.size());
            for (usize i = 0; i < p.size(); ++i)
            {
                along[i] = Vec3::dot(p[i] - mid, axis);
                away[i]  = (p[i] - mid - axis * along[i]).length();
            }
            // Single ranks, not whole sorts: a creature of 500,000 triangles is done while the game runs.
            const auto rank = [](std::vector<f32>& v, usize n) { std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(n), v.end()); return v[n]; };
            const f32 radius = rank(away, (std::min)(static_cast<usize>(static_cast<f32>(away.size()) * inside), away.size() - 1));
            if (radius < 0.012f) continue;                       // fingers, eyelids
            const f32 from = (std::min)(rank(along, along.size() / 50) + radius, 0.0f), to = (std::max)(rank(along, along.size() - 1 - along.size() / 50) - radius, 0.0f);
            out.push_back({ j, mid + axis * from, mid + axis * to, radius });
        }
        std::sort(out.begin(), out.end(), [](const BodyCapsule& a, const BodyCapsule& b) { return a.radius > b.radius; });
        if (out.size() > 32) out.resize(32);
        return out;
    }

    FurStyle furStyleOf(const MeshAsset& mesh)
    {
        const u64 covered = bodyOfCovered(mesh.path);  // T23.3: it keeps its style under clothes
        if ((covered ? covered : mesh.id) == AssetDatabase::idFromPath(kCreatureMesh)) return creatureFur;
        return [](const Vec3&, const Vec3& n, f32 chance) {
            FurPoint f{};
            f.length    = 0.022f + 0.012f * chance;
            f.direction = Vec3{ 0, -1, 0 } - n * Vec3::dot(Vec3{ 0, -1, 0 }, n) + n * 0.45f;
            return f;
        };
    }

    std::string checkFur()
    {
        const MeshData m = makeCreatureBody(2.5f);
        const std::vector<FurStrand> a = growFur(m.vertices, m.indices, 20000, creatureFur), b = growFur(m.vertices, m.indices, 20000, creatureFur);
        if (a.size() != 19968) return "wrong number of strands";
        if (std::memcmp(a.data(), b.data(), a.size() * sizeof(FurStrand)) != 0) return "not the same twice";
        f32 widest = 0.0f;
        for (usize c = 0; c < a.size(); c += kFurChunk)
        {
            Vec3 first{};
            for (u32 r = 0; r < kFurChunk; ++r)
            {
                const FurStrand& s = a[c + r];
                if (s.triangle >= m.indices.size() / 3) return "a strand without a triangle";
                if ((s.bary & 0xFFFFu) + (s.bary >> 16) > 65536u) return "a root outside its triangle";
                const Vertex &v0 = m.vertices[m.indices[s.triangle * 3]], &v1 = m.vertices[m.indices[s.triangle * 3 + 1]], &v2 = m.vertices[m.indices[s.triangle * 3 + 2]];
                const Vec3 p = (v0.position + v1.position + v2.position) * (1.0f / 3.0f);
                if (r == 0) first = p;
                else widest += (p - first).length();
                if (creatureFur(p, (v0.normal + v1.normal + v2.normal).normalized(), 0.5f).density <= 0.0f) return "fur on bare skin";
            }
        }
        widest /= static_cast<f32>(a.size());
        if (widest > 0.15f) return "chunks are not patches";  // 312 of them on 1.6 square metres: 7 cm wide

        // T13.8: the coat has the length, colour and place of the strands around it.
        const std::vector<FurCoatVertex> coat = furCoat(m.vertices, creatureFur);
        const f32 area = furArea(m.vertices, m.indices, coat);
        if (area < 0.5f || area > 4.0f) return "a coat of the wrong size";
        f64 lengths = 0.0, coatLengths = 0.0, red = 0.0, coatRed = 0.0;
        for (const FurStrand& s : a)
        {
            const FurCoatVertex& c = coat[m.indices[s.triangle * 3]];
            const auto linear = [](u32 look) { const f64 r = (look & 255u) / 255.0; return r * r; };
            lengths += s.shape >> 20;  coatLengths += c.shape >> 20;
            red += linear(s.look);     coatRed += linear(c.look);
        }
        if (std::fabs(coatLengths / lengths - 1.0) > 0.08) return "a coat of another length";
        if (std::fabs(coatRed / red - 1.0) > 0.08) return "a coat of another colour";

        // T13.4: guides near their strands, on skin that faces the same way, and weights that add up.
        const std::vector<u32> links = linkFur(m.vertices, m.indices, a);
        const auto normalOf = [&](const FurStrand& s) {
            const f32 u = static_cast<f32>(s.bary & 0xFFFFu) / 65535.0f, v = static_cast<f32>(s.bary >> 16) / 65535.0f;
            return (m.vertices[m.indices[s.triangle * 3]].normal * (1.0f - u - v) + m.vertices[m.indices[s.triangle * 3 + 1]].normal * u + m.vertices[m.indices[s.triangle * 3 + 2]].normal * v).normalized();
        };
        f32 mean = 0.0f;
        usize wrong = 0;
        for (usize i = 0; i < a.size(); ++i)
        {
            const u32 id[3] = { links[i * 2] & 0xFFFFu, links[i * 2] >> 16, links[i * 2 + 1] & 0xFFFFu };
            const f32 w1 = static_cast<f32>(links[i * 2 + 1] >> 16 & 255u) / 255.0f, w2 = static_cast<f32>(links[i * 2 + 1] >> 24) / 255.0f, w[3] = { 1.0f - w1 - w2, w1, w2 };
            if (w[0] < -1e-4f) return "guide weights above one";
            for (u32 k = 0; k < 3; ++k)
            {
                if (id[k] >= a.size() / kFurChunk) return "a guide that does not exist";
                if (w[k] < 0.05f) continue;
                const FurStrand& g = a[usize{ id[k] } * kFurChunk];
                if (Vec3::dot(normalOf(a[i]), normalOf(g)) < 0.25f) ++wrong;
                mean += w[k] * (m.vertices[m.indices[g.triangle * 3]].position - m.vertices[m.indices[a[i].triangle * 3]].position).length();
            }
        }
        if (wrong > a.size() / 50) return "guides on the other side";     // a strand without any guide near it keeps its own chunk's
        mean /= static_cast<f32>(a.size());
        if (mean > 0.08f) return "guides far from their strands";
        const std::vector<BodyCapsule> body = bodyCapsules(m.vertices, m.skinWeights);
        if (body.size() < 8) return "no capsules for the limbs";
        usize inside = 0;
        for (const Vertex& v : m.vertices)
            for (const BodyCapsule& c : body)
            {
                const Vec3 ab = c.b - c.a, d = v.position - c.a;
                if ((d - ab * std::clamp(Vec3::dot(d, ab) / (std::max)(ab.lengthSq(), 1e-8f), 0.0f, 1.0f)).length() < c.radius * 0.7f) { ++inside; break; }
            }
        if (inside > m.vertices.size() / 5) return "capsules thicker than the body";
        return {};
    }
}

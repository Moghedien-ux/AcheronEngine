#include <Acheron/World/TreeGenerator.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        constexpr u32 kTreeLods = 4;
        constexpr f32 kLeafShare[kTreeLods] = { 1.0f, 0.42f, 0.16f, 0.06f };  // leaves kept per level; the rest grow to cover for the others

        struct Rng
        {
            u32 s;
            explicit Rng(u32 seed) : s(seed * 747796405u + 2891336453u) { if (s == 0) s = 1; }
            u32 next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
            f32 unit() { return static_cast<f32>(next() >> 8) / 16777216.0f; }
            f32 range(f32 a, f32 b) { return a + (b - a) * unit(); }
            Vec3 ball()
            {
                for (;;)
                {
                    const Vec3 v{ range(-1, 1), range(-1, 1), range(-1, 1) };
                    if (v.lengthSq() <= 1.0f && v.lengthSq() > 1e-4f) return v;
                }
            }
        };

        struct Node
        {
            Vec3 p{};
            i32 parent{ -1 };
            f32 along{ 0.0f };    // m of branch since the trunk (0 = trunk)
            f32 phase{ 0.0f };    // of the main branch it belongs to
            f32 radius{ 0.0f };
            i32 thickest{ -1 };   // child that continues the branch
            u32 children{ 0 };
        };

        struct Leaf
        {
            Vec3 p{}, dir{}, up{};
            f32 size{ 1.0f }, rank{ 0.0f }, along{ 0.0f }, phase{ 0.0f };
            u32 tile{ 0 };
        };

        struct Builder
        {
            const TreeParams& t;
            Rng rng;
            std::vector<Node> nodes;
            std::vector<Leaf> leaves;
            MeshData mesh;
            Vec3 crown{};      // centre, for the soft normals
            f32 reach{ 1.0f }; // m of branch at which the sway is full

            explicit Builder(const TreeParams& p) : t(p), rng(p.seed) {}

            i32 add(const Vec3& p, i32 parent, bool trunk, f32 phase = -1.0f)
            {
                Node n{};
                n.p      = p;
                n.parent = parent;
                if (parent >= 0)
                {
                    const Node& q = nodes[static_cast<usize>(parent)];
                    n.along = trunk ? 0.0f : q.along + (p - q.p).length();
                    n.phase = phase >= 0.0f ? phase : q.along > 0.0f ? q.phase : rng.unit();
                }
                nodes.push_back(n);
                return static_cast<i32>(nodes.size()) - 1;
            }

            // Space colonisation: every point pulls at the nearest node, the node grows towards the mean pull, points that were reached vanish.
            void growBroadleaf()
            {
                std::vector<Vec3> points;
                const f32 crownHeight = (std::max)(t.height - t.trunkHeight, 0.5f);
                crown = { 0.0f, t.trunkHeight + crownHeight * 0.42f, 0.0f };
                struct Lobe { Vec3 c; f32 r; };
                std::vector<Lobe> lobes;
                lobes.push_back({ { 0.0f, t.trunkHeight + crownHeight * 0.55f, 0.0f }, 0.62f });
                for (u32 i = 0; i < t.lobes; ++i)
                {
                    const f32 a = (static_cast<f32>(i) + rng.range(-0.3f, 0.3f)) * 2.399963f, y = (static_cast<f32>(i) + 0.5f) / static_cast<f32>(t.lobes);
                    const f32 out = std::sqrt((std::max)(1.0f - (y * 1.7f - 0.7f) * (y * 1.7f - 0.7f), 0.05f)) * 0.62f * t.crownRadius;
                    lobes.push_back({ { std::cos(a) * out, t.trunkHeight + crownHeight * (0.16f + 0.7f * y), std::sin(a) * out }, rng.range(0.36f, 0.5f) });
                }
                points.reserve(t.attractors);
                while (points.size() < t.attractors)
                {
                    const Lobe& l = lobes[static_cast<usize>(rng.unit() * 0.9999f * static_cast<f32>(lobes.size()))];
                    Vec3 b = rng.ball();
                    b = b * (std::pow(b.length(), 0.45f) / b.length());  // more of them near the surface, where the light is
                    const Vec3 p = l.c + Vec3{ b.x * l.r * t.crownRadius, b.y * l.r * crownHeight * 0.62f, b.z * l.r * t.crownRadius };
                    if (p.y > t.trunkHeight * 0.75f + 0.05f) points.push_back(p);
                }

                for (u32 s = 0; s < t.stems; ++s)
                {
                    Vec3 p{ 0, 0, 0 }, lean{ rng.range(-0.07f, 0.07f), 1.0f, rng.range(-0.07f, 0.07f) };
                    if (t.stems > 1)
                    {
                        const f32 a = (static_cast<f32>(s) + rng.unit() * 0.6f) / static_cast<f32>(t.stems) * kTwoPi;
                        p    = Vec3{ std::cos(a), 0.0f, std::sin(a) } * (t.trunkRadius * 2.5f);
                        lean = Vec3{ std::cos(a) * 0.55f, 1.0f, std::sin(a) * 0.55f };
                    }
                    p.y = -0.25f;  // below the ground, for slopes
                    i32 last = add(p, -1, true);
                    while (nodes.back().p.y < t.trunkHeight)
                    {
                        lean = (lean + Vec3{ rng.range(-0.07f, 0.07f), 0.03f, rng.range(-0.07f, 0.07f) }).normalized();
                        last = add(nodes.back().p + lean * t.step, last, true);
                    }
                }

                const f32 influence = t.step * 12.0f, reached = t.step * 1.5f;
                std::vector<i32> nearest(points.size(), -1);
                std::vector<f32> nearD(points.size(), 1e30f);
                std::vector<Vec3> pull;
                usize tested = 0;
                for (u32 round = 0; round < 300 && !points.empty(); ++round)
                {
                    for (usize i = 0; i < points.size(); ++i)
                        for (usize n = tested; n < nodes.size(); ++n)
                        {
                            const f32 d = (points[i] - nodes[n].p).lengthSq();
                            if (d < nearD[i]) { nearD[i] = d; nearest[i] = static_cast<i32>(n); }
                        }
                    tested = nodes.size();
                    for (usize i = 0; i < points.size();)
                    {
                        if (nearD[i] > reached * reached) { ++i; continue; }
                        points[i] = points.back(); nearest[i] = nearest.back(); nearD[i] = nearD.back();
                        points.pop_back(); nearest.pop_back(); nearD.pop_back();
                    }
                    pull.assign(nodes.size(), Vec3{ 0, 0, 0 });
                    bool any = false;
                    for (usize i = 0; i < points.size(); ++i)
                    {
                        if (round > 24 && nearD[i] > influence * influence) continue;
                        pull[static_cast<usize>(nearest[i])] += (points[i] - nodes[static_cast<usize>(nearest[i])].p).normalized();
                        any = true;
                    }
                    if (!any) break;
                    bool grew = false;
                    const usize count = nodes.size();
                    for (usize n = 0; n < count; ++n)
                    {
                        if (pull[n].lengthSq() < 1e-8f) continue;
                        Vec3 d = pull[n].normalized();
                        // Keep some of the direction it came from: branches bend, they do not zigzag.
                        if (nodes[n].parent >= 0) d = d + (nodes[n].p - nodes[static_cast<usize>(nodes[n].parent)].p).normalized() * 0.35f;
                        d = (d + rng.ball() * 0.18f + Vec3{ 0.0f, 0.06f - 0.2f * t.droop, 0.0f }).normalized();
                        if (nodes[n].children >= 3) continue;
                        ++nodes[n].children;
                        add(nodes[n].p + d * t.step, static_cast<i32>(n), false);
                        grew = true;
                    }
                    if (!grew) break;
                }
                reach = (std::max)(t.crownRadius * 1.2f, 0.5f);
            }

            void growConifer()
            {
                crown = { 0.0f, t.height * 0.35f, 0.0f };
                reach = (std::max)(t.crownRadius * 1.1f, 0.5f);
                i32 last = add({ 0.0f, -0.25f, 0.0f }, -1, true);
                std::vector<i32> trunk{ last };
                const f32 tip = t.height * 0.985f;
                while (nodes.back().p.y < tip)
                {
                    const f32 y = nodes.back().p.y + t.step;
                    last = add({ std::sin(y * 0.55f + static_cast<f32>(t.seed)) * 0.05f, y, std::cos(y * 0.43f) * 0.05f }, last, true);
                    trunk.push_back(last);
                }
                f32 turn = rng.unit() * kTwoPi;
                for (f32 y = t.trunkHeight; y < t.height - 0.35f;)
                {
                    const f32 up = (y - t.trunkHeight) / (t.height - t.trunkHeight);
                    const u32 count = 5 + static_cast<u32>(rng.unit() * 2.99f);
                    for (u32 b = 0; b < count; ++b)
                    {
                        const f32 a = turn + (static_cast<f32>(b) + rng.range(-0.25f, 0.25f)) / static_cast<f32>(count) * kTwoPi;
                        const f32 length = (std::max)(t.crownRadius * std::pow(1.0f - up, 0.72f) * rng.range(0.72f, 1.08f), 0.3f);
                        const f32 at = y + rng.range(-0.18f, 0.18f);
                        i32 from = trunk[(std::min)(static_cast<usize>((std::max)(at + 0.25f, 0.0f) / t.step), trunk.size() - 1)];
                        const Vec3 out{ std::cos(a), 0.0f, std::sin(a) };
                        // Old branches hang and turn up at their tips, young ones rise.
                        const f32 rise = -0.42f + 1.05f * up;
                        const f32 seg = t.step * 1.05f, phase = rng.unit();
                        Vec3 p = nodes[static_cast<usize>(from)].p;
                        const u32 steps = (std::max)(static_cast<u32>(length / seg + 0.5f), 1u);  // seg: m per node
                        for (u32 k = 0; k < steps; ++k)
                        {
                            const f32 s = (static_cast<f32>(k) + 0.5f) / static_cast<f32>(steps);
                            const Vec3 d = (out + Vec3{ 0.0f, rise + 0.45f * s * s, 0.0f } + rng.ball() * 0.06f).normalized();
                            p    = p + d * (length / static_cast<f32>(steps));
                            from = add(p, from, false, phase);
                            // Sprays of needles to both sides, shorter towards the tip.
                            const Vec3 side = Vec3::cross(d, Vec3{ 0, 1, 0 }).normalized(), top = Vec3::cross(side, d).normalized();
                            const f32 spray = t.leafLength * (0.55f + 0.75f * (1.0f - s)) * (0.6f + 0.4f * (std::min)(length / t.crownRadius, 1.0f));
                            for (i32 e = -1; e <= 1; e += 2)
                                for (u32 two = 0; two < 2; ++two)
                                {
                                    Leaf l{};
                                    l.p     = p - d * (length / static_cast<f32>(steps) * (static_cast<f32>(two) * 0.5f + rng.range(0.0f, 0.25f)));
                                    // One lies in the plane of the branch, the other hangs from it: seen from the side the tree is as full as from above.
                                    const f32 hang = two == 0 ? t.droop * rng.range(0.2f, 0.7f) : rng.range(0.7f, 1.6f);
                                    l.dir   = (d * rng.range(0.55f, 0.85f) + side * static_cast<f32>(e) - Vec3{ 0.0f, hang, 0.0f }).normalized();
                                    l.up    = (top + side * (two == 0 ? 0.0f : static_cast<f32>(e) * rng.range(0.6f, 1.4f)) + rng.ball() * 0.3f).normalized();
                                    l.size  = spray / t.leafLength * rng.range(0.85f, 1.15f);
                                    l.along = nodes[static_cast<usize>(from)].along;
                                    l.phase = phase;
                                    leaves.push_back(l);
                                }
                            if (k + 1 == steps)
                            {
                                Leaf l{};
                                l.p = p - d * 0.05f; l.dir = d; l.up = top; l.size = spray / t.leafLength;
                                l.along = nodes[static_cast<usize>(from)].along; l.phase = phase;
                                leaves.push_back(l);
                            }
                        }
                    }
                    turn += 1.1f;
                    y += t.step * (1.55f - 0.6f * up);
                }
                for (u32 i = 0; i < 9; ++i)  // the leader
                {
                    const f32 a = static_cast<f32>(i) * 2.4f, low = static_cast<f32>(i / 3) * 0.22f;
                    Leaf top{};
                    top.p    = nodes[static_cast<usize>(last)].p - Vec3{ 0, 0.25f + low, 0 };
                    top.dir  = Vec3{ std::cos(a) * (0.25f + low), 1.0f, std::sin(a) * (0.25f + low) }.normalized();
                    top.up   = { std::cos(a), 0.0f, std::sin(a) };
                    top.size = 0.55f;
                    leaves.push_back(top);
                }
            }

            // Pipe model: a branch is as thick as all it carries (da Vinci's rule with exponent 2.3).
            void thicken()
            {
                constexpr f32 kExp = 2.3f, kTwig = 0.005f;
                std::vector<f32> sum(nodes.size(), 0.0f), best(nodes.size(), 0.0f);
                for (usize i = nodes.size(); i-- > 0;)
                {
                    Node& n = nodes[i];
                    n.radius = sum[i] > 0.0f ? std::pow(sum[i], 1.0f / kExp) : kTwig;
                    if (n.parent < 0) continue;
                    const usize p = static_cast<usize>(n.parent);
                    sum[p] += std::pow(n.radius, kExp);
                    // The trunk continues as the trunk; elsewhere the thickest child does.
                    const f32 weight = n.radius + (n.along == 0.0f ? 100.0f : 0.0f);
                    if (weight > best[p]) { best[p] = weight; nodes[p].thickest = static_cast<i32>(i); }
                }
                f32 root = 0.0f;
                for (const Node& n : nodes) if (n.parent < 0) root = (std::max)(root, n.radius);
                const f32 scale = (t.trunkRadius - kTwig) / (std::max)(root - kTwig, 1e-4f);
                for (Node& n : nodes)
                {
                    n.radius = kTwig + (n.radius - kTwig) * scale;
                    if (t.conifer && n.along == 0.0f) n.radius = (std::max)(t.trunkRadius * std::pow((std::max)(1.0f - n.p.y / t.height, 0.0f), 0.85f), 0.012f);
                    if (t.conifer && n.along > 0.0f) n.radius = (std::min)(n.radius, 0.035f);
                    if (n.along == 0.0f && t.stems == 1) n.radius *= 1.0f + 0.75f * std::exp(-(std::max)(n.p.y, 0.0f) / (t.trunkRadius * 1.3f));  // root flare
                }
            }

            void growLeaves()
            {
                if (t.conifer || t.fern) return;
                std::vector<u32> ends;
                for (u32 i = 0; i < nodes.size(); ++i)
                    if (nodes[i].along > 0.0f && nodes[i].radius < 0.016f) ends.push_back(i);
                if (ends.empty()) return;
                const f32 each = static_cast<f32>(t.leaves) / static_cast<f32>(ends.size());
                f32 due = 0.0f;
                for (const u32 e : ends)
                {
                    const Node& n = nodes[e];
                    const Vec3 a = nodes[static_cast<usize>(n.parent)].p, d = (n.p - a).normalized();
                    const Vec3 s = Vec3::cross(d, std::fabs(d.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized(), u = Vec3::cross(s, d);
                    for (due += each; due >= 1.0f; due -= 1.0f)
                    {
                        Leaf l{};
                        const f32 ang = rng.unit() * kTwoPi, off = rng.range(0.0f, 1.0f);
                        const Vec3 out = s * std::cos(ang) + u * std::sin(ang);
                        l.p     = a + (n.p - a) * off + out * (n.radius + t.leafLength * rng.range(0.1f, 0.75f));  // twigs too fine to draw hold them
                        l.dir   = (out * 0.8f + d * 0.6f + rng.ball() * 0.45f - Vec3{ 0.0f, 0.1f + 1.1f * t.droop, 0.0f }).normalized();
                        l.up    = (Vec3{ 0.0f, 1.0f, 0.0f } + rng.ball() * 0.75f + (l.p - crown).normalized() * 0.5f).normalized();
                        l.size  = rng.range(0.7f, 1.15f);
                        l.along = n.along;
                        l.phase = n.phase;
                        leaves.push_back(l);
                    }
                }
            }

            [[nodiscard]] f32 sway(f32 along) const { return std::pow((std::min)(along / reach, 1.0f), 1.3f); }

            void vertex(const Vec3& p, const Vec3& n, const Vec3& tangent, f32 sign, f32 u, f32 v, f32 branch, f32 phase, f32 leaf)
            {
                Vertex x{};
                x.position = p;
                x.normal   = n;
                x.tangent  = Vec4((tangent - n * Vec3::dot(n, tangent)).normalized(), packTreeWind(sign, branch, phase, leaf));
                x.uv       = { u, v };
                mesh.vertices.push_back(x);
            }

            // Bark: a tube per branch. The left half of the atlas holds the bark, periodic both ways.
            void tubes(u32 lod, std::vector<u32>& out)
            {
                static constexpr f32 kMin[kTreeLods] = { 0.0f, 0.009f, 0.022f, 0.05f };
                static constexpr u32 kSkip[kTreeLods] = { 1, 2, 3, 4 };
                std::vector<u32> chain;
                for (u32 start = 0; start < nodes.size(); ++start)
                {
                    const Node& s = nodes[start];
                    if (s.parent >= 0 && nodes[static_cast<usize>(s.parent)].thickest == static_cast<i32>(start)) continue;  // inside another chain
                    chain.clear();
                    if (s.parent >= 0) chain.push_back(static_cast<u32>(s.parent));
                    for (i32 n = static_cast<i32>(start); n >= 0 && (nodes[static_cast<usize>(n)].radius >= kMin[lod] || nodes[static_cast<usize>(n)].along == 0.0f); n = nodes[static_cast<usize>(n)].thickest)
                        chain.push_back(static_cast<u32>(n));
                    if (chain.size() < 2) continue;
                    const f32 r0 = s.radius;
                    if (r0 < kMin[lod]) continue;
                    u32 sides = r0 > 0.12f ? 12u : r0 > 0.05f ? 8u : r0 > 0.02f ? 5u : 3u;
                    if (lod > 0) sides = (std::max)(sides * 2 / (lod + 2), 3u);
                    const f32 around = 1.0f / (2.0f * kTwoPi * (std::max)(r0, 0.03f));  // v per metre: texels stay square
                    Vec3 side{ 1, 0, 0 };
                    f32 v = s.phase * 7.0f;
                    Vec3 last = nodes[chain[0]].p;
                    u32 rings = 0;
                    for (usize k = 0; k < chain.size(); ++k)
                    {
                        if (k % kSkip[lod] != 0 && k + 1 != chain.size()) continue;
                        const Node& n = nodes[chain[k]];
                        const Vec3 before = nodes[chain[k > 0 ? k - 1 : 0]].p, after = nodes[chain[(std::min)(k + 1, chain.size() - 1)]].p;
                        const Vec3 d = (after - before).normalized();
                        side = side - d * Vec3::dot(side, d);
                        if (side.lengthSq() < 1e-4f) side = Vec3::cross(d, std::fabs(d.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 0, 0, 1 });
                        side = side.normalized();
                        const Vec3 up = Vec3::cross(d, side);
                        const bool joint = k == 0 && s.parent >= 0;
                        const f32 r = joint ? r0 * 1.15f : k + 1 == chain.size() ? n.radius * 0.35f : n.radius;
                        v += (n.p - last).length() * around;
                        last = n.p;
                        const f32 bw = joint ? sway(n.along) : sway(n.along), ph = n.along > 0.0f ? n.phase : s.phase;
                        const u32 base = static_cast<u32>(mesh.vertices.size());
                        for (u32 j = 0; j <= sides; ++j)
                        {
                            const f32 a = static_cast<f32>(j) / static_cast<f32>(sides) * kTwoPi;
                            const Vec3 nrm = side * std::cos(a) + up * std::sin(a), tan = up * std::cos(a) - side * std::sin(a);
                            // Roots: the flare is not round.
                            const f32 lobe = n.along == 0.0f && t.stems == 1 && !t.conifer ? 1.0f + 0.22f * std::sin(a * 5.0f + s.phase * 6.0f) * std::exp(-(std::max)(n.p.y, 0.0f) / 0.5f) : 1.0f;
                            vertex(n.p + nrm * (r * lobe), nrm, tan, 1.0f, 0.5f * static_cast<f32>(j) / static_cast<f32>(sides), v, bw, ph, 0.0f);
                        }
                        if (rings++ > 0)
                            for (u32 j = 0; j < sides; ++j)
                            {
                                const u32 a = base - sides - 1 + j, b = base + j;
                                triangle(out, a, b, a + 1);
                                triangle(out, a + 1, b, b + 1);
                            }
                    }
                }
            }

            // A rosette of fronds that rise and arch over.
            void growFern()
            {
                crown = { 0.0f, -0.25f * t.height, 0.0f };
                reach = 1.0f;
                add({ 0.0f, 0.02f, 0.0f }, add({ 0.0f, -0.06f, 0.0f }, -1, true), true);
                for (u32 i = 0; i < t.leaves; ++i)
                {
                    const f32 a = static_cast<f32>(i) * 2.39996f + rng.range(-0.3f, 0.3f), inner = static_cast<f32>(i) / static_cast<f32>(t.leaves);
                    const Vec3 out{ std::cos(a), 0.0f, std::sin(a) };
                    Leaf l{};
                    l.p     = out * rng.range(0.01f, 0.05f);
                    l.dir   = (out + Vec3{ 0.0f, 1.0f + 1.7f * inner, 0.0f } + rng.ball() * 0.12f).normalized();
                    l.up    = (Vec3{ 0.0f, 1.0f, 0.0f } + rng.ball() * 0.2f).normalized();
                    l.size  = rng.range(0.75f, 1.1f);
                    l.along = 0.3f;
                    l.phase = rng.unit();
                    leaves.push_back(l);
                }
            }

            // Front faces are decided by the vertex normals (as fixWindingToNormals does).
            void triangle(std::vector<u32>& out, u32 a, u32 b, u32 c, const Vec3* facing = nullptr)
            {
                const Vec3 pa = mesh.vertices[a].position, n = Vec3::cross(mesh.vertices[b].position - pa, mesh.vertices[c].position - pa);
                const f32 s = Vec3::dot(n, facing ? *facing : mesh.vertices[a].normal + mesh.vertices[b].normal + mesh.vertices[c].normal);
                if (n.lengthSq() < 1e-16f) return;
                if (s >= 0.0f) out.insert(out.end(), { a, b, c });
                else out.insert(out.end(), { a, c, b });
            }

            void leafMeshes(u32 lod, std::vector<u32>& out)
            {
                const f32 grow = t.fern ? 1.0f : std::pow(kLeafShare[lod], -0.42f);
                static constexpr u32 kTwigs[kTreeLods] = { 6, 2, 0, 0 }, kFronds[kTreeLods] = { 11, 6, 3, 1 };
                for (const Leaf& l : leaves)
                {
                    if (!t.fern && l.rank >= kLeafShare[lod]) continue;
                    const f32 len = t.leafLength * l.size * (t.conifer ? std::pow(grow, 0.75f) : grow), wid = t.leafWidth * l.size * grow * 0.5f;
                    const Vec3 side = Vec3::cross(l.dir, l.up).normalized(), nrm = Vec3::cross(side, l.dir).normalized();
                    const Vec3 soft = (l.p - crown).normalized();  // the crown shades like one round volume
                    const f32 bw = sway(l.along), u0 = 0.5f + 0.25f * static_cast<f32>(l.tile & 1u), v0 = 0.5f * static_cast<f32>(l.tile >> 1);
                    const auto put = [&](f32 x, f32 y, f32 lift, f32 face) {
                        const Vec3 p = l.p + l.dir * (len * y) + side * (wid * x) + nrm * (lift * wid) - Vec3{ 0.0f, (0.12f + (t.fern ? 0.9f : 0.3f) * t.droop) * len * y * y, 0.0f };
                        const Vec3 n = (nrm * (face * 0.55f) + soft * 0.8f + side * (face * x * 0.15f)).normalized();
                        vertex(p, n, side, face, u0 + 0.125f + 0.105f * x, v0 + 0.03f + 0.44f * y, bw, l.phase, t.conifer || t.fern ? y * 0.45f : 0.25f + 0.75f * y);
                    };
                    for (f32 face = 1.0f; face >= -1.0f; face -= 2.0f)
                    {
                        const Vec3 facing = nrm * face;
                        const u32 b = static_cast<u32>(mesh.vertices.size());
                        const u32 pairs = t.fern ? kFronds[lod] : t.conifer ? kTwigs[lod] : 0u;
                        if (pairs == 0)
                        {
                            // A leaf folded along its midrib.
                            put(0, 0, 0, face); put(-1, 0.42f, 0.35f, face); put(1, 0.42f, 0.35f, face); put(0, 1, 0, face);
                            triangle(out, b, b + 2, b + 3, &facing);
                            triangle(out, b, b + 3, b + 1, &facing);
                            continue;
                        }
                        if (t.conifer && lod == 0)
                        {
                            // A branchlet: narrow, uneven twigs swept forward along a thin axis.
                            u32 h = static_cast<u32>(l.rank * 16777216.0f) * 2654435761u + 1u;
                            const auto chance = [&] { h ^= h << 13; h ^= h >> 17; h ^= h << 5; return static_cast<f32>(h >> 8) / 16777216.0f; };
                            for (u32 k = 0; k < pairs * 2u; ++k)
                            {
                                const f32 s = k & 1u ? 1.0f : -1.0f, y0 = (static_cast<f32>(k) * 0.5f + 0.35f * chance()) / static_cast<f32>(pairs);
                                const f32 w = std::sin((0.3f + 0.62f * y0) * 3.14159f) * (0.55f + 0.6f * chance()), tip = (std::min)(y0 + 0.2f + 0.2f * chance(), 1.05f);
                                const u32 q = static_cast<u32>(mesh.vertices.size());
                                const f32 lift = 0.35f * (chance() - 0.6f);
                                put(0, y0, 0.05f, face); put(0, (std::min)(y0 + 0.1f, 1.0f), 0.05f, face); put(s * w, tip, lift, face);
                                triangle(out, q, q + 1, q + 2, &facing);
                            }
                            const u32 q = static_cast<u32>(mesh.vertices.size());
                            put(-0.09f, 0, 0.05f, face); put(0.09f, 0, 0.05f, face); put(0, 1.12f, 0, face);
                            triangle(out, q, q + 1, q + 2, &facing);
                            continue;
                        }
                        // A fan along the axis: fern fronds, and sprays of needles from afar.
                        for (u32 k = 0; k < pairs; ++k)
                        {
                            const f32 y0 = static_cast<f32>(k) / static_cast<f32>(pairs), y1 = (static_cast<f32>(k) + 0.8f) / static_cast<f32>(pairs);
                            const f32 w = std::sin((0.22f + 0.72f * y0) * 3.14159f), tip = (std::min)(y1 + 0.16f, 1.0f);
                            const u32 q = static_cast<u32>(mesh.vertices.size());
                            put(0, y0, 0.05f, face); put(0, y1, 0.05f, face); put(-w, tip, -0.12f, face); put(w, tip, -0.12f, face);
                            triangle(out, q, q + 1, q + 2, &facing);
                            triangle(out, q, q + 1, q + 3, &facing);
                        }
                        const u32 q = static_cast<u32>(mesh.vertices.size());
                        put(-0.14f, 0.8f, 0, face); put(0.14f, 0.8f, 0, face); put(0, 1.12f, 0, face);
                        triangle(out, q, q + 1, q + 2, &facing);
                    }
                }
            }

            MeshData build()
            {
                if (t.fern) growFern();
                else if (t.conifer) growConifer();
                else growBroadleaf();
                thicken();
                growLeaves();
                for (Leaf& l : leaves) { l.rank = rng.unit(); l.tile = rng.next() >> 30; }
                mesh.windHierarchy = true;
                for (u32 lod = 0; lod < kTreeLods; ++lod)
                {
                    std::vector<u32> idx;
                    tubes(lod, idx);
                    leafMeshes(lod, idx);
                    if (idx.empty()) break;
                    if (lod == 0) mesh.indices = std::move(idx);
                    else
                    {
                        // Swaps where the leaves that grow stay below about a pixel.
                        static constexpr f32 kError[kTreeLods] = { 0.0f, 0.2f, 0.5f, 1.1f };
                        mesh.lods.push_back({ std::move(idx), kError[lod] * t.leafLength * (t.conifer ? 0.4f : 1.0f) });
                    }
                }
                return std::move(mesh);
            }

        };

        // ---- atlas -------------------------------------------------------------------------
        constexpr u32 kAtlas = 1024;

        f32 hash2(i32 x, i32 y, u32 seed)
        {
            u32 h = static_cast<u32>(x) * 374761393u + static_cast<u32>(y) * 668265263u + seed * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFFFu) / 16777215.0f;
        }
        // Value noise with `px` x `py` cells per tile, periodic; x, y in tiles.
        f32 noise(f32 x, f32 y, i32 px, i32 py, u32 seed)
        {
            x *= static_cast<f32>(px); y *= static_cast<f32>(py);
            const f32 fx = std::floor(x), fy = std::floor(y);
            const i32 ix = static_cast<i32>(fx), iy = static_cast<i32>(fy);
            f32 u = x - fx, v = y - fy;
            u = u * u * (3.0f - 2.0f * u); v = v * v * (3.0f - 2.0f * v);
            const auto h = [&](i32 a, i32 b) { return hash2(((a % px) + px) % px, ((b % py) + py) % py, seed); };
            const f32 a = h(ix, iy) + (h(ix + 1, iy) - h(ix, iy)) * u, b = h(ix, iy + 1) + (h(ix + 1, iy + 1) - h(ix, iy + 1)) * u;
            return a + (b - a) * v;
        }

        struct TreeLook
        {
            u32 bark{ 0 };        // 0 furrowed, 1 birch, 2 scaly
            Vec3 barkDark, barkLight, leaf, leafAlt;
            f32 leafRoughness{ 0.5f };
            bool needles{ false };
        };
        struct Texel { Vec3 color; f32 height, thickness, roughness; };

        Texel atlasTexel(const TreeLook& k, f32 x, f32 y)
        {
            Texel o{};
            if (x < 0.5f)
            {
                const f32 u = x * 2.0f;
                const f32 wx = (noise(u, y, 5, 5, 3) - 0.5f) * 0.09f, fine = noise(u, y, 96, 128, 9);
                f32 h = 0.0f;
                if (k.bark == 1)
                {
                    const f32 line = noise(u, y + wx * 0.1f, 5, 56, 21) * noise(u, y, 14, 90, 22), scar = noise(u, y, 4, 7, 23);
                    const f32 dark = std::clamp((line - 0.52f) * 7.0f, 0.0f, 1.0f) * 0.85f + std::clamp((scar - 0.8f) * 7.0f, 0.0f, 1.0f);
                    h = 0.75f - 0.45f * (std::min)(dark, 1.0f) + 0.08f * fine;
                    o.color = k.barkLight * (0.86f + 0.2f * noise(u, y, 9, 12, 24)) * (1.0f - (std::min)(dark, 1.0f)) + k.barkDark * (std::min)(dark, 1.0f);
                }
                else
                {
                    const i32 cx = k.bark == 0 ? 11 : 14, cy = k.bark == 0 ? 4 : 18;
                    const f32 a = 1.0f - std::fabs(noise(u + wx, y, cx, cy, 5) * 2.0f - 1.0f), b = 1.0f - std::fabs(noise(u + wx * 1.4f, y, cx * 2, cy * 3, 6) * 2.0f - 1.0f);
                    const f32 crack = std::pow(a, 5.0f) * 0.8f + std::pow(b, 5.0f) * 0.45f;
                    h = std::clamp(1.0f - crack, 0.0f, 1.0f) * 0.85f + fine * 0.15f;
                    const f32 moss = k.bark == 0 ? std::clamp((noise(u, y, 6, 6, 8) - 0.6f) * 3.0f, 0.0f, 0.5f) * h : 0.0f;
                    o.color = k.barkDark + (k.barkLight - k.barkDark) * (h * (0.7f + 0.3f * noise(u, y, 7, 9, 7)));
                    o.color = o.color * (1.0f - moss) + Vec3{ 0.07f, 0.09f, 0.025f } * moss;
                }
                o.height    = h;
                o.thickness = 1.0f;
                o.roughness = 0.9f;
                return o;
            }
            const f32 tu = (x - 0.5f) * 4.0f, tv = y * 2.0f;
            const u32 tile = (tu >= 1.0f ? 1u : 0u) + (tv >= 1.0f ? 2u : 0u);
            const f32 lx = std::clamp((tu - std::floor(tu) - 0.5f) / 0.42f, -1.2f, 1.2f), ly = (tv - std::floor(tv) - 0.06f) / 0.88f, ax = std::fabs(lx);
            const f32 mix = static_cast<f32>(tile) / 3.0f, grain = noise(x, y, 180, 180, 31);
            o.color = (k.leaf + (k.leafAlt - k.leaf) * mix) * (0.85f + 0.3f * grain);
            o.roughness = k.leafRoughness;
            if (k.needles)
            {
                const f32 s = std::fabs(std::sin((ly * 34.0f - ax * 9.0f) * 3.14159f)), wood = std::clamp(1.0f - ax * 14.0f, 0.0f, 1.0f);
                o.color  = o.color * (0.55f + 0.65f * s) * (1.0f - wood) + Vec3{ 0.09f, 0.055f, 0.03f } * wood;
                o.height = s;
                o.thickness = 0.05f + 0.5f * wood;
                return o;
            }
            const f32 rib = std::clamp(1.0f - ax * 16.0f, 0.0f, 1.0f), s = ly * 8.0f - ax * 2.6f, f = std::fabs(s - std::floor(s + 0.5f));
            const f32 vein = std::clamp(1.0f - f * 11.0f, 0.0f, 1.0f) * std::clamp(1.0f - ax * 0.9f, 0.0f, 1.0f), v = (std::max)(rib, vein * 0.6f);
            o.color     = o.color * (1.0f + 0.12f * (1.0f - ax)) + Vec3{ 0.10f, 0.12f, 0.03f } * (v * 0.55f);
            o.height    = 0.6f - 0.35f * v + 0.05f * grain;
            o.thickness = 0.03f + 0.10f * v;
            return o;
        }

        u8 srgb8(f32 v)
        {
            v = std::clamp(v, 0.0f, 1.0f);
            v = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
            return static_cast<u8>(v * 255.0f + 0.5f);
        }
        u8 unorm8(f32 v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

        u64 makeTreeMaterial(AssetDatabase& assets, const char* name, const TreeLook& k)
        {
            constexpr u64 kVersion = 1;
            std::vector<Texel> texels;
            const auto need = [&] {
                if (!texels.empty()) return;
                texels.resize(static_cast<usize>(kAtlas) * kAtlas);
                for (u32 y = 0; y < kAtlas; ++y)
                    for (u32 x = 0; x < kAtlas; ++x)
                        texels[static_cast<usize>(y) * kAtlas + x] = atlasTexel(k, (static_cast<f32>(x) + 0.5f) / kAtlas, (static_cast<f32>(y) + 0.5f) / kAtlas);
            };
            const auto texture = [&](const char* what, TextureKind kind, auto&& write) {
                return assets.addTextureSource(std::format("generated://tree/{}/{}", name, what), std::format("{} {}", name, what), kind, kVersion,
                    [&](std::vector<u8>& rgba, u32& w, u32& h) {
                        need();
                        w = h = kAtlas;
                        rgba.resize(texels.size() * 4);
                        for (u32 y = 0; y < kAtlas; ++y)
                            for (u32 x = 0; x < kAtlas; ++x) write(x, y, &rgba[(static_cast<usize>(y) * kAtlas + x) * 4]);
                        return true;
                    });
            };
            const auto at = [&](u32 x, u32 y) -> const Texel& { return texels[static_cast<usize>(y % kAtlas) * kAtlas + x]; };
            MaterialAsset m{};
            m.name             = name;
            m.shadingModel     = ShadingModel::TwoSidedFoliage;
            m.baseColor        = { 1, 1, 1 };
            m.metallic         = 0.0f;
            m.roughness        = 1.0f;
            m.subsurfaceColor  = Vec3{ (std::min)(k.leaf.x * 5.5f, 1.0f), (std::min)(k.leaf.y * 4.5f, 1.0f), k.leaf.z * 2.0f };
            m.subsurfaceRadius = k.needles ? 0.45f : 0.85f;
            m.flags            = 2u;
            m.baseColorTexture.id = texture("Color", TextureKind::Color, [&](u32 x, u32 y, u8* o) {
                const Vec3& c = at(x, y).color;
                o[0] = srgb8(c.x); o[1] = srgb8(c.y); o[2] = srgb8(c.z); o[3] = 255;
            });
            // R thickness, G roughness, B metallic: one texture for both slots.
            m.thicknessTexture.id = m.metallicRoughnessTexture.id = texture("Thickness Roughness", TextureKind::Linear, [&](u32 x, u32 y, u8* o) {
                o[0] = unorm8(at(x, y).thickness); o[1] = unorm8(at(x, y).roughness); o[2] = 0; o[3] = 255;
            });
            m.normalTexture.id = texture("Normal", TextureKind::Normal, [&](u32 x, u32 y, u8* o) {
                const bool bark = x < kAtlas / 2;
                const u32 lo = bark ? 0u : kAtlas / 2, l = lo + (x - lo + kAtlas / 2 - 1) % (kAtlas / 2), r = lo + (x - lo + 1) % (kAtlas / 2);
                const f32 s = bark ? 5.0f : 1.6f;
                const Vec3 n = Vec3{ (at(l, y).height - at(r, y).height) * s, (at(x, y + kAtlas - 1).height - at(x, y + 1).height) * s, 1.0f }.normalized();
                o[0] = unorm8(n.x * 0.5f + 0.5f); o[1] = unorm8(n.y * 0.5f + 0.5f); o[2] = unorm8(n.z * 0.5f + 0.5f); o[3] = 255;
            });
            return assets.addMaterial(std::string("builtin://material/") + name, std::move(m));
        }

        struct BuiltinTree
        {
            const char* mesh;
            const char* name;
            const char* material;
            TreeParams params;
        };
        const std::vector<BuiltinTree>& builtinTrees()
        {
            static const std::vector<BuiltinTree> trees = [] {
                std::vector<BuiltinTree> v;
                TreeParams oak{};
                oak.seed = 11; oak.height = 11.5f; oak.trunkHeight = 2.6f; oak.trunkRadius = 0.30f; oak.crownRadius = 5.0f; oak.attractors = 1500; oak.leaves = 15000; oak.leafLength = 0.25f; oak.leafWidth = 0.17f; oak.lobes = 9;
                v.push_back({ "builtin://mesh/tree_oak", "Oak", "Oak Tree", oak });
                oak.seed = 29; oak.height = 8.5f; oak.trunkHeight = 2.2f; oak.trunkRadius = 0.19f; oak.crownRadius = 3.3f; oak.attractors = 900; oak.leaves = 8500; oak.lobes = 6;
                v.push_back({ "builtin://mesh/tree_oak_young", "Young Oak", "Oak Tree", oak });
                TreeParams birch{};
                birch.seed = 5; birch.height = 13.0f; birch.trunkHeight = 3.8f; birch.trunkRadius = 0.15f; birch.crownRadius = 3.0f; birch.attractors = 1300; birch.leaves = 13000; birch.leafLength = 0.17f; birch.leafWidth = 0.13f; birch.droop = 0.55f; birch.lobes = 8;
                v.push_back({ "builtin://mesh/tree_birch", "Birch", "Birch Tree", birch });
                TreeParams fir{};
                fir.conifer = true; fir.seed = 3; fir.height = 16.0f; fir.trunkHeight = 1.3f; fir.trunkRadius = 0.23f; fir.crownRadius = 3.3f; fir.step = 0.36f; fir.leafLength = 0.72f; fir.leafWidth = 0.44f; fir.droop = 0.35f;
                v.push_back({ "builtin://mesh/tree_fir", "Fir", "Fir Tree", fir });
                fir.seed = 8; fir.height = 7.5f; fir.trunkHeight = 0.4f; fir.trunkRadius = 0.11f; fir.crownRadius = 1.9f; fir.step = 0.3f; fir.leafLength = 0.55f; fir.leafWidth = 0.34f;
                v.push_back({ "builtin://mesh/tree_fir_young", "Young Fir", "Fir Tree", fir });
                TreeParams shrub{};
                shrub.seed = 17; shrub.height = 1.7f; shrub.trunkHeight = 0.25f; shrub.trunkRadius = 0.028f; shrub.crownRadius = 1.15f; shrub.attractors = 320; shrub.step = 0.1f; shrub.leaves = 2600; shrub.leafLength = 0.11f; shrub.leafWidth = 0.065f; shrub.stems = 5; shrub.lobes = 5;
                v.push_back({ "builtin://mesh/shrub", "Shrub", "Oak Tree", shrub });
                TreeParams fern{};
                fern.fern = true; fern.seed = 23; fern.height = 0.35f; fern.trunkHeight = 0.0f; fern.trunkRadius = 0.012f; fern.crownRadius = 0.6f; fern.leaves = 13; fern.leafLength = 0.68f; fern.leafWidth = 0.24f; fern.droop = 0.42f;
                v.push_back({ "builtin://mesh/fern", "Fern", "Birch Tree", fern });
                return v;
            }();
            return trees;
        }

        u64 treeMaterial(AssetDatabase& assets, std::string_view name)
        {
            TreeLook k{};
            if (name == "Birch Tree")
            {
                k.bark = 1; k.barkDark = { 0.035f, 0.03f, 0.028f }; k.barkLight = { 0.62f, 0.60f, 0.55f };
                k.leaf = { 0.115f, 0.20f, 0.035f }; k.leafAlt = { 0.20f, 0.24f, 0.04f }; k.leafRoughness = 0.42f;
            }
            else if (name == "Fir Tree")
            {
                k.bark = 2; k.barkDark = { 0.05f, 0.032f, 0.022f }; k.barkLight = { 0.24f, 0.155f, 0.105f };
                k.leaf = { 0.035f, 0.085f, 0.030f }; k.leafAlt = { 0.06f, 0.12f, 0.035f }; k.leafRoughness = 0.55f; k.needles = true;
            }
            else
            {
                k.bark = 0; k.barkDark = { 0.04f, 0.03f, 0.022f }; k.barkLight = { 0.24f, 0.19f, 0.14f };
                k.leaf = { 0.065f, 0.135f, 0.025f }; k.leafAlt = { 0.125f, 0.17f, 0.03f }; k.leafRoughness = 0.45f;
            }
            return makeTreeMaterial(assets, std::string(name).c_str(), k);
        }
    }

    MeshData makeTree(const TreeParams& params) { return Builder(params).build(); }

    bool loadBuiltinTree(AssetDatabase& assets, u64 id)
    {
        if (id == 0) return false;
        for (const BuiltinTree& t : builtinTrees())
        {
            const u64 material = AssetDatabase::idFromPath(std::string("builtin://material/") + t.material);
            if (id == material)
            {
                if (!assets.material(id)) (void)treeMaterial(assets, t.material);
                return true;
            }
            if (id != AssetDatabase::idFromPath(t.mesh)) continue;
            if (!assets.mesh(id))
            {
                const auto t0 = std::chrono::steady_clock::now();
                MeshData m = makeTree(t.params);
                std::string levels = std::format("{}", m.indices.size() / 3);
                for (const auto& l : m.lods) levels += std::format(" / {}", l.indices.size() / 3);
                const usize vertices = m.vertices.size();
                const f32 grow = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count();
                (void)assets.addMesh(t.mesh, t.name, std::move(m), false);
                ACH_LOG_INFO("Trees", "{}: {} triangles, {} vertices, grown in {:.0f} ms, added in {:.0f} ms.", t.name, levels, vertices, grow,
                    std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count() - grow);
            }
            return true;
        }
        return false;
    }

    std::string checkBuiltinTrees()
    {
        for (const BuiltinTree& t : builtinTrees())
        {
            const MeshData a = makeTree(t.params), b = makeTree(t.params);
            if (a.indices != b.indices || a.vertices.size() != b.vertices.size() || std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(Vertex)) != 0) return std::format("{}: not the same twice", t.name);
            if (a.lods.size() + 1 != kTreeLods) return std::format("{}: {} levels", t.name, a.lods.size() + 1);
            usize previous = a.indices.size();
            f32 error = 0.0f;
            for (const auto& l : a.lods)
            {
                if (l.indices.empty() || l.indices.size() * 10 > previous * 7 || l.error <= error) return std::format("{}: level with {} triangles after {}", t.name, l.indices.size() / 3, previous / 3);
                previous = l.indices.size();
                error    = l.error;
                for (const u32 i : l.indices) if (i >= a.vertices.size()) return std::format("{}: index out of range", t.name);
            }
            for (const u32 i : a.indices) if (i >= a.vertices.size()) return std::format("{}: index out of range", t.name);
            f32 top = 0.0f;
            for (const Vertex& v : a.vertices)
            {
                const f32 w = std::fabs(v.tangent.w), n = v.normal.length();
                if (!(w >= 1.0f && w <= 4194304.0f) || w != std::floor(w) || !(n > 0.99f && n < 1.01f) || !(v.position.lengthSq() < 1e4f)) return std::format("{}: bad vertex", t.name);
                if (!t.params.fern && v.position.y < 0.2f && std::fabs(v.position.x) + std::fabs(v.position.z) < t.params.trunkRadius && t.params.stems == 1 && ((static_cast<u32>(w) - 1u) & 127u) > 24u) return std::format("{}: the foot of the trunk sways", t.name);
                top = (std::max)(top, v.position.y);
            }
            if (top < t.params.height * 0.75f || top > t.params.height * 1.3f) return std::format("{}: {:.1f} m high instead of {:.1f}", t.name, top, t.params.height);
        }
        return {};
    }

    void loadReferencedTrees(Scene& scene, AssetDatabase& assets)
    {
        // T15.1: most objects share a few assets; those seen a moment ago need no lookup.
        std::array<u64, 256> meshes{}, materials{};
        const auto want = [&](u64 mesh, u64 material) {
            if (meshes[mesh & 255u] == mesh && materials[material & 255u] == material) return;
            meshes[mesh & 255u]        = mesh;
            materials[material & 255u] = material;
            if (mesh != 0 && !assets.mesh(mesh)) (void)loadBuiltinTree(assets, mesh);
            if (material != 0 && !assets.material(material)) (void)loadBuiltinTree(assets, material);
        };
        auto& reg = scene.registry();
        reg.each<FoliageComponent>([&](ecs::EntityId, FoliageComponent& f) { want(f.mesh.id, f.material.id); });
        reg.each<BiomeSpeciesComponent>([&](ecs::EntityId, BiomeSpeciesComponent& s) {
            want(s.mesh.id, s.material.id);
            want(s.mesh2.id, s.material2.id);
            want(s.mesh3.id, s.material3.id);
            want(s.mesh4.id, s.material4.id);
        });
        reg.each<MeshRendererComponent>([&](ecs::EntityId, MeshRendererComponent& m) { want(m.mesh.id, m.material.id); });
    }
}

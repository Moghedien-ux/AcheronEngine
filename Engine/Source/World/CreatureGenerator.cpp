// T13.1: the procedural creature. See CreatureGenerator.h and Docs/Graphics/Phase13.md.
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Hero.h>
#include <Acheron/World/FighterClips.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Components.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <thread>
#include <unordered_map>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        // ---- helpers -----------------------------------------------------------------------
        f32 sat(f32 v) { return std::clamp(v, 0.0f, 1.0f); }
        f32 smooth(f32 a, f32 b, f32 v) { const f32 t = sat((v - a) / (b - a)); return t * t * (3.0f - 2.0f * t); }
        f32 mix(f32 a, f32 b, f32 t) { return a + (b - a) * t; }
        Vec3 mix(const Vec3& a, const Vec3& b, f32 t) { return a + (b - a) * t; }
        f32 smin(f32 a, f32 b, f32 k) { const f32 h = (std::max)(k - std::fabs(a - b), 0.0f) / k; return (std::min)(a, b) - h * h * k * 0.25f; }
        f32 smax(f32 a, f32 b, f32 k) { return -smin(-a, -b, k); }

        void parallelFor(u32 count, const std::function<void(u32)>& body)
        {
            const u32 n = (std::min)(std::clamp(std::thread::hardware_concurrency(), 1u, 16u), (std::max)(count, 1u));
            std::atomic<u32> next{ 0 };
            const auto work = [&] { for (u32 i = next++; i < count; i = next++) body(i); };
            std::vector<std::thread> threads;
            for (u32 i = 1; i < n; ++i) threads.emplace_back(work);
            work();
            for (auto& t : threads) t.join();
        }

        f32 hash3(i32 x, i32 y, i32 z, u32 seed)
        {
            u32 h = static_cast<u32>(x) * 374761393u + static_cast<u32>(y) * 668265263u + static_cast<u32>(z) * 1440662683u + seed * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            h = (h ^ (h >> 15)) * 2654435761u;
            return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFFFu) / 16777215.0f;
        }
        f32 noise3(const Vec3& p, u32 seed)
        {
            const f32 fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
            const i32 x = static_cast<i32>(fx), y = static_cast<i32>(fy), z = static_cast<i32>(fz);
            f32 u = p.x - fx, v = p.y - fy, w = p.z - fz;
            u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v); w = w * w * (3 - 2 * w);
            const auto h = [&](i32 a, i32 b, i32 c) { return hash3(x + a, y + b, z + c, seed); };
            return mix(mix(mix(h(0, 0, 0), h(1, 0, 0), u), mix(h(0, 1, 0), h(1, 1, 0), u), v),
                       mix(mix(h(0, 0, 1), h(1, 0, 1), u), mix(h(0, 1, 1), h(1, 1, 1), u), v), w);
        }
        f32 fbm3(Vec3 p, u32 seed, u32 octaves)
        {
            f32 sum = 0, amp = 0.5f, total = 0;
            for (u32 i = 0; i < octaves; ++i) { sum += noise3(p, seed + i) * amp; total += amp; amp *= 0.5f; p = p * 2.03f + Vec3{ 11.3f, 4.7f, 7.9f }; }
            return sum / total;
        }

        // ---- skeleton ----------------------------------------------------------------------
        // Right side at +x; the creature looks along +z. Rest pose: arms about 45 degrees out.
        const Vec3 kHead{ 0.0f, 1.535f, 0.04f };  // centre of the head
        const Vec3 kEye{ 0.0315f, 1.5325f, 0.1115f };
        constexpr f32 kEyeRadius = 0.0150f;
        const Vec3 kShoulder{ 0.165f, 1.315f, -0.01f }, kElbow{ 0.387f, 1.129f, -0.01f }, kWrist{ 0.589f, 0.939f, 0.024f };
        const Vec3 kThigh{ 0.095f, 0.83f, 0.0f }, kKnee{ 0.115f, 0.46f, 0.015f }, kAnkle{ 0.115f, 0.085f, -0.02f }, kBall{ 0.125f, 0.03f, 0.095f };
        const std::array<Vec3, 9> kTail{ Vec3{ 0, 0.90f, -0.085f }, Vec3{ 0, 0.83f, -0.17f }, Vec3{ 0, 0.72f, -0.25f }, Vec3{ 0, 0.59f, -0.32f }, Vec3{ 0, 0.47f, -0.41f },
                                         Vec3{ 0, 0.40f, -0.53f }, Vec3{ 0, 0.42f, -0.65f }, Vec3{ 0, 0.52f, -0.72f }, Vec3{ 0, 0.63f, -0.72f } };

        struct Finger { Vec3 p[4]; f32 r[4]; };
        struct HandFrame { Vec3 u, s, n; };  // along the hand, towards the thumb, out of the palm
        HandFrame handFrame()
        {
            const Vec3 u = (kWrist - kElbow).normalized();
            const Vec3 n = (Vec3{ -0.68f, -0.72f, 0.0f } - u * Vec3::dot(Vec3{ -0.68f, -0.72f, 0.0f }, u)).normalized();
            Vec3 s = Vec3::cross(u, n).normalized();
            if (s.z < 0) s = -s;
            return { u, s, n };
        }
        std::array<Finger, 5> fingers()  // index, middle, ring, little, thumb
        {
            const HandFrame h = handFrame();
            std::array<Finger, 5> out{};
            const f32 side[4] = { 0.0295f, 0.0100f, -0.0100f, -0.0285f }, start[4] = { 0.088f, 0.092f, 0.089f, 0.081f }, fan[4] = { 0.10f, 0.02f, -0.06f, -0.15f }, len[4] = { 1.0f, 1.1f, 1.04f, 0.82f };
            for (u32 f = 0; f < 4; ++f)
            {
                Finger& o = out[f];
                o.p[0] = kWrist + h.u * start[f] + h.s * side[f];
                f32 bend = 0.10f;
                const f32 l[3] = { 0.040f, 0.027f, 0.022f };
                for (u32 i = 0; i < 3; ++i)
                {
                    const Vec3 along = (h.u + h.s * fan[f]).normalized();
                    o.p[i + 1] = o.p[i] + (along * std::cos(bend) + h.n * std::sin(bend)) * (l[i] * len[f]);
                    bend += 0.22f;
                }
                const f32 w = f == 3 ? 0.86f : 1.0f;
                o.r[0] = 0.0102f * w; o.r[1] = 0.0092f * w; o.r[2] = 0.0083f * w; o.r[3] = 0.0070f * w;
            }
            Finger& t = out[4];
            t.p[0] = kWrist + h.u * 0.026f + h.s * 0.024f + h.n * 0.006f;
            t.p[1] = t.p[0] + (h.u * 0.62f + h.s * 0.70f + h.n * 0.30f).normalized() * 0.040f;
            t.p[2] = t.p[1] + (h.u * 0.80f + h.s * 0.45f + h.n * 0.36f).normalized() * 0.032f;
            t.p[3] = t.p[2] + (h.u * 0.90f + h.s * 0.22f + h.n * 0.38f).normalized() * 0.024f;
            t.r[0] = 0.0150f; t.r[1] = 0.0120f; t.r[2] = 0.0102f; t.r[3] = 0.0082f;
            return out;
        }

        enum Bone : i32
        {
            Hips, Spine1, Spine2, Chest, Neck, Head, Jaw, EyeR, EyeL,
            ClavR, UpperArmR, ForearmR, HandR, IndexR1, IndexR2, IndexR3, MiddleR1, MiddleR2, MiddleR3, RingR1, RingR2, RingR3, LittleR1, LittleR2, LittleR3, ThumbR1, ThumbR2, ThumbR3,
            ThighR, ShinR, FootR, ToesR,
            ClavL, UpperArmL, ForearmL, HandL, IndexL1, IndexL2, IndexL3, MiddleL1, MiddleL2, MiddleL3, RingL1, RingL2, RingL3, LittleL1, LittleL2, LittleL3, ThumbL1, ThumbL2, ThumbL3,
            ThighL, ShinL, FootL, ToesL,
            Tail1, Tail2, Tail3, Tail4, Tail5, Tail6, Tail7, Tail8,
            BoneCount
        };
        constexpr i32 kSide = ClavL - ClavR;  // right bone + kSide = left bone
        i32 mirrorBone(i32 b) { return b == EyeR ? EyeL : b >= ClavR && b < ClavL ? b + kSide : b; }

        struct BoneDef { std::string name; i32 parent; Vec3 at; };
        const std::vector<BoneDef>& boneDefs()
        {
            static const std::vector<BoneDef> defs = [] {
                std::vector<BoneDef> d(BoneCount);
                const auto set = [&](i32 b, const char* n, i32 parent, const Vec3& at) { d[static_cast<usize>(b)] = { n, parent, at }; };
                set(Hips, "Hips", -1, { 0, 0.88f, 0 });
                set(Spine1, "Spine1", Hips, { 0, 0.98f, -0.01f });
                set(Spine2, "Spine2", Spine1, { 0, 1.09f, -0.015f });
                set(Chest, "Chest", Spine2, { 0, 1.21f, -0.015f });
                set(Neck, "Neck", Chest, { 0, 1.365f, -0.005f });
                set(Head, "Head", Neck, { 0, 1.455f, 0.015f });
                set(Jaw, "Jaw", Head, { 0, 1.505f, 0.045f });
                set(EyeR, "EyeR", Head, kEye);
                set(EyeL, "EyeL", Head, { -kEye.x, kEye.y, kEye.z });
                const auto fs = fingers();
                for (i32 side = 0; side < 2; ++side)
                {
                    const i32 o = side * kSide;
                    const char tag = side ? 'L' : 'R';
                    const auto put = [&](i32 b, const std::string& n, i32 parent, Vec3 at) { if (side) at.x = -at.x; set(b + o, (n + tag).c_str(), parent, at); };
                    put(ClavR, "Clavicle", Chest, { 0.03f, 1.325f, 0.01f });
                    put(UpperArmR, "UpperArm", ClavR + o, kShoulder);
                    put(ForearmR, "Forearm", UpperArmR + o, kElbow);
                    put(HandR, "Hand", ForearmR + o, kWrist);
                    static const char* kNames[5] = { "Index", "Middle", "Ring", "Little", "Thumb" };
                    for (i32 f = 0; f < 5; ++f)
                        for (i32 i = 0; i < 3; ++i)
                        {
                            const i32 b = IndexR1 + f * 3 + i;
                            put(b, std::string(kNames[f]) + static_cast<char>('1' + i), i == 0 ? HandR + o : b - 1 + o, fs[static_cast<usize>(f)].p[i]);
                        }
                    put(ThighR, "Thigh", Hips, kThigh);
                    put(ShinR, "Shin", ThighR + o, kKnee);
                    put(FootR, "Foot", ShinR + o, kAnkle);
                    put(ToesR, "Toes", FootR + o, kBall);
                }
                for (i32 i = 0; i < 8; ++i) set(Tail1 + i, std::format("Tail{}", i + 1).c_str(), i == 0 ? Hips : Tail1 + i - 1, kTail[static_cast<usize>(i)]);
                return d;
            }();
            return defs;
        }
        u32 boneDistance(i32 a, i32 b)  // steps in the hierarchy
        {
            const auto& d = boneDefs();
            u32 up = 0;
            for (i32 x = a; x >= 0; x = d[static_cast<usize>(x)].parent, ++up)
            {
                u32 down = 0;
                for (i32 y = b; y >= 0; y = d[static_cast<usize>(y)].parent, ++down) if (x == y) return up + down;
            }
            return 99;
        }

        // ---- the field ---------------------------------------------------------------------
        struct Prim
        {
            bool cone{ true }, cut{ false }, slab{ false };  // slab: an elliptic disc of thickness 2 r.y
            Vec3 a, b;               // cone: ends; ellipsoid: a = centre
            f32 ra{ 0 }, rb{ 0 };
            Vec3 r, ax, ay, az;      // ellipsoid radii and axes
            f32 k{ 0.01f };          // blend width
            i32 bone{ 0 };
        };

        f32 primDistance(const Prim& s, const Vec3& p)
        {
            if (s.cone)
            {
                const Vec3 ab = s.b - s.a, ap = p - s.a;
                const f32 t = sat(Vec3::dot(ap, ab) / (std::max)(ab.lengthSq(), 1e-12f));
                return (ap - ab * t).length() - mix(s.ra, s.rb, t);
            }
            const Vec3 d = p - s.a, q{ Vec3::dot(d, s.ax), Vec3::dot(d, s.ay), Vec3::dot(d, s.az) };
            if (s.slab)
            {
                const f32 l0 = std::sqrt(q.x * q.x / (s.r.x * s.r.x) + q.z * q.z / (s.r.z * s.r.z)), l1 = std::sqrt(q.x * q.x / std::pow(s.r.x, 4.0f) + q.z * q.z / std::pow(s.r.z, 4.0f));
                const f32 e2 = l1 < 1e-6f ? -(std::min)(s.r.x, s.r.z) : l0 * (l0 - 1.0f) / l1, ey = std::fabs(q.y) - s.r.y, ox = (std::max)(e2, 0.0f), oy = (std::max)(ey, 0.0f);
                return std::sqrt(ox * ox + oy * oy) + (std::min)((std::max)(e2, ey), 0.0f);
            }
            const Vec3 e = q / s.r;
            const f32 k0 = e.length(), k1 = (e / s.r).length();
            return k1 < 1e-6f ? -(std::min)({ s.r.x, s.r.y, s.r.z }) : k0 * (k0 - 1.0f) / k1;
        }

        class Field
        {
        public:
            static const Field& get() { static const Field f; return f; }

            // Signed distance (about; exact near the surface), capped at kFar.
            static constexpr f32 kFar = 0.06f;
            [[nodiscard]] f32 operator()(const Vec3& world) const
            {
                Vec3 p = world;
                const f32 round = 0.0025f + 0.0125f * smooth(1.45f, 1.39f, p.y) * smooth(0.80f, 0.88f, p.y) * smooth(-0.13f, -0.10f, p.z);
                p.x = std::sqrt(p.x * p.x + round * round);  // both sides from one, without a crease in the middle
                const std::vector<u16>* list = cell(p);
                if (!list) return kFar;
                f32 d = kFar;
                for (const u16 i : *list)
                {
                    const Prim& s = m_prims[i];
                    const f32 e = primDistance(s, p);
                    d = s.cut ? smax(d, -e, s.k) : smin(d, e, s.k);
                }
                if (p.y < 0.03f) d = smax(d, 0.001f - p.y, 0.006f);  // flat soles
                return d;
            }
            [[nodiscard]] Vec3 gradient(const Vec3& p, f32 e) const
            {
                const Field& f = *this;
                const Vec3 g{ f({ p.x + e, p.y, p.z }) - f({ p.x - e, p.y, p.z }), f({ p.x, p.y + e, p.z }) - f({ p.x, p.y - e, p.z }), f({ p.x, p.y, p.z + e }) - f({ p.x, p.y, p.z - e }) };
                return g.lengthSq() > 1e-16f ? g.normalized() : Vec3{ 0, 1, 0 };
            }
            [[nodiscard]] const std::vector<Prim>& prims() const { return m_prims; }

            // Distance to the lips, for colour and creases (head space, x >= 0).
            [[nodiscard]] static f32 lips(const Vec3& q)
            {
                const auto seg = [&](const Vec3& a, const Vec3& b, f32 ra, f32 rb) { Prim s; s.a = a; s.b = b; s.ra = ra; s.rb = rb; return primDistance(s, q); };
                return (std::min)({ seg(kUpper[0], kUpper[1], 0.0056f, 0.0052f), seg(kUpper[1], kUpper[2], 0.0052f, 0.0028f), seg(kLower[0], kLower[1], 0.0064f, 0.0057f), seg(kLower[1], kLower[2], 0.0057f, 0.0028f) });
            }

        private:
            inline static const Vec3 kUpper[3]{ { 0, -0.0572f, 0.1068f }, { 0.018f, -0.0566f, 0.1015f }, { 0.0355f, -0.0608f, 0.0820f } };
            inline static const Vec3 kLower[3]{ { 0, -0.0672f, 0.1045f }, { 0.017f, -0.0666f, 0.0990f }, { 0.0350f, -0.0630f, 0.0805f } };

            Prim& cone(i32 bone, const Vec3& a, const Vec3& b, f32 ra, f32 rb, f32 k)
            {
                Prim s; s.a = a; s.b = b; s.ra = ra; s.rb = rb; s.k = k; s.bone = bone;
                m_prims.push_back(s);
                return m_prims.back();
            }
            Prim& ellipsoid(i32 bone, const Vec3& c, const Vec3& r, f32 k, const Vec3& ax = { 1, 0, 0 }, const Vec3& ay = { 0, 1, 0 })
            {
                Prim s; s.cone = false; s.a = c; s.r = r; s.k = k; s.bone = bone;
                s.ay = ay.normalized(); s.ax = (ax - s.ay * Vec3::dot(ax, s.ay)).normalized(); s.az = Vec3::cross(s.ax, s.ay);
                m_prims.push_back(s);
                return m_prims.back();
            }

            Field()
            {
                torso(); arm(); leg(); tail(); head();
                // Which shapes matter where: 4 cm cells.
                m_lists.resize(static_cast<usize>(kNx) * kNy * kNz);
                for (u32 z = 0; z < kNz; ++z)
                    for (u32 y = 0; y < kNy; ++y)
                        for (u32 x = 0; x < kNx; ++x)
                        {
                            const Vec3 c = kLo + Vec3{ (static_cast<f32>(x) + 0.5f) * kCell, (static_cast<f32>(y) + 0.5f) * kCell, (static_cast<f32>(z) + 0.5f) * kCell };
                            auto& l = m_lists[(static_cast<usize>(z) * kNy + y) * kNx + x];
                            for (usize i = 0; i < m_prims.size(); ++i)
                                if (primDistance(m_prims[i], c) < kCell * 0.87f + m_prims[i].k + 0.045f) l.push_back(static_cast<u16>(i));
                        }
            }

            void torso()
            {
                ellipsoid(Hips, { 0, 0.895f, -0.005f }, { 0.122f, 0.10f, 0.092f }, 0.04f);
                ellipsoid(Spine1, { 0, 1.02f, 0.0f }, { 0.113f, 0.14f, 0.086f }, 0.05f);
                ellipsoid(Spine1, { 0, 0.99f, 0.040f }, { 0.080f, 0.105f, 0.056f }, 0.04f);      // belly
                ellipsoid(Spine2, { 0, 1.15f, -0.002f }, { 0.132f, 0.13f, 0.103f }, 0.05f);
                ellipsoid(Chest, { 0, 1.255f, -0.012f }, { 0.148f, 0.115f, 0.108f }, 0.04f);
                ellipsoid(Chest, { 0.068f, 1.262f, 0.068f }, { 0.074f, 0.050f, 0.034f }, 0.035f);  // pectoral
                ellipsoid(Spine2, { 0.103f, 1.17f, -0.040f }, { 0.046f, 0.120f, 0.054f }, 0.055f);  // latissimus
                ellipsoid(Chest, { 0.078f, 1.27f, -0.092f }, { 0.055f, 0.074f, 0.022f }, 0.045f);   // shoulder blade
                cone(Chest, { 0.012f, 1.385f, -0.035f }, { 0.135f, 1.335f, -0.022f }, 0.046f, 0.040f, 0.04f);  // trapezius
                ellipsoid(Hips, { 0.064f, 0.865f, -0.060f }, { 0.070f, 0.082f, 0.060f }, 0.045f);   // gluteus
                cone(Chest, { 0.016f, 1.343f, 0.058f }, { 0.140f, 1.345f, 0.022f }, 0.0115f, 0.0110f, 0.022f).bone = ClavR;
                cone(Neck, { 0, 1.33f, -0.012f }, { 0, 1.475f, 0.010f }, 0.062f, 0.054f, 0.035f);
                cone(Neck, { 0.052f, 1.482f, 0.004f }, { 0.014f, 1.350f, 0.050f }, 0.0135f, 0.0115f, 0.018f);
                cone(Neck, { 0, 1.455f, 0.052f }, { 0, 1.40f, 0.052f }, 0.017f, 0.014f, 0.02f);    // larynx
            }

            void arm()
            {
                const Vec3 u = (kElbow - kShoulder).normalized(), v = (kWrist - kElbow).normalized(), fwd{ 0, 0, 1 };
                ellipsoid(UpperArmR, { 0.180f, 1.308f, -0.006f }, { 0.060f, 0.072f, 0.060f }, 0.035f, { 1, 0, 0 }, u);  // deltoid
                cone(UpperArmR, kShoulder, kElbow, 0.045f, 0.034f, 0.03f);
                ellipsoid(UpperArmR, kShoulder + (kElbow - kShoulder) * 0.52f + fwd * 0.016f, { 0.033f, 0.088f, 0.034f }, 0.018f, fwd, u);
                ellipsoid(UpperArmR, kShoulder + (kElbow - kShoulder) * 0.48f - fwd * 0.018f + Vec3{ 0.008f, 0.008f, 0 }, { 0.032f, 0.098f, 0.034f }, 0.018f, fwd, u);
                ellipsoid(ForearmR, kElbow - fwd * 0.006f + Vec3{ 0.004f, 0.006f, 0 }, { 0.034f, 0.036f, 0.034f }, 0.018f);
                cone(ForearmR, kElbow, kWrist, 0.035f, 0.0225f, 0.02f);
                ellipsoid(ForearmR, kElbow + (kWrist - kElbow) * 0.30f + fwd * 0.012f, { 0.034f, 0.095f, 0.036f }, 0.02f, fwd, v);
                ellipsoid(ForearmR, kElbow + (kWrist - kElbow) * 0.27f - fwd * 0.014f, { 0.030f, 0.085f, 0.032f }, 0.02f, fwd, v);
                const HandFrame h = handFrame();
                ellipsoid(HandR, kWrist + h.u * 0.004f, { 0.0265f, 0.030f, 0.0195f }, 0.018f, h.s, h.u);
                ellipsoid(HandR, kWrist + h.u * 0.052f, { 0.0405f, 0.054f, 0.0175f }, 0.014f, h.s, h.u);
                ellipsoid(HandR, kWrist + h.u * 0.038f + h.s * 0.022f + h.n * 0.009f, { 0.017f, 0.032f, 0.014f }, 0.012f, h.s, (h.u + h.s * 0.35f).normalized());  // ball of the thumb
                ellipsoid(HandR, kWrist + h.u * 0.042f - h.s * 0.023f + h.n * 0.008f, { 0.013f, 0.036f, 0.012f }, 0.012f, h.s, h.u);
                const auto fs = fingers();
                for (i32 f = 0; f < 5; ++f)
                {
                    const Finger& g = fs[static_cast<usize>(f)];
                    if (f < 4) cone(HandR, kWrist + h.u * 0.02f + (g.p[0] - kWrist - h.u * 0.02f) * 0.35f - h.n * 0.004f, g.p[0] - h.n * 0.003f, 0.007f, 0.0102f, 0.010f);  // knuckle ridge
                    for (i32 i = 0; i < 3; ++i)
                    {
                        const i32 b = IndexR1 + f * 3 + i;
                        cone(b, g.p[i], g.p[i + 1], g.r[i], g.r[i + 1], i == 0 ? 0.0065f : 0.004f);
                        if (i > 0) ellipsoid(b, g.p[i] - h.n * (g.r[i] * 0.22f), { g.r[i] * 0.99f, g.r[i] * 1.15f, g.r[i] * 0.90f }, 0.005f, h.s, h.u);  // joint
                        const Vec3 mid = (g.p[i] + g.p[i + 1]) * 0.5f + h.n * (g.r[i] * 0.42f);
                        ellipsoid(b, mid, { g.r[i] * 0.80f, (g.p[i + 1] - g.p[i]).length() * 0.42f, g.r[i] * 0.72f }, 0.003f, h.s, g.p[i + 1] - g.p[i]);           // pad
                    }
                }
            }

            void leg()
            {
                const Vec3 u = (kKnee - kThigh).normalized(), v = (kAnkle - kKnee).normalized(), side{ 1, 0, 0 };
                cone(ThighR, kThigh, kKnee, 0.078f, 0.047f, 0.035f);
                ellipsoid(ThighR, kThigh + (kKnee - kThigh) * 0.44f + Vec3{ 0.010f, 0, 0.026f }, { 0.052f, 0.165f, 0.046f }, 0.03f, side, u);
                ellipsoid(ThighR, kThigh + (kKnee - kThigh) * 0.44f + Vec3{ 0.0f, 0, -0.028f }, { 0.052f, 0.155f, 0.042f }, 0.03f, side, u);
                ellipsoid(ShinR, kKnee + Vec3{ 0, 0.004f, 0.021f }, { 0.032f, 0.040f, 0.030f }, 0.018f);
                cone(ShinR, kKnee, kAnkle, 0.045f, 0.0275f, 0.025f);
                ellipsoid(ShinR, kKnee + (kAnkle - kKnee) * 0.30f + Vec3{ 0.004f, 0, -0.024f }, { 0.043f, 0.112f, 0.040f }, 0.025f, side, v);
                cone(ShinR, kKnee + (kAnkle - kKnee) * 0.15f + Vec3{ 0, 0, 0.024f }, kAnkle + Vec3{ 0, 0.03f, 0.017f }, 0.017f, 0.013f, 0.02f);
                ellipsoid(FootR, kAnkle, { 0.0325f, 0.034f, 0.034f }, 0.02f);
                cone(FootR, kAnkle + Vec3{ 0, 0.03f, -0.026f }, { 0.114f, 0.035f, -0.062f }, 0.013f, 0.020f, 0.018f);  // heel tendon
                ellipsoid(FootR, { 0.114f, 0.030f, -0.052f }, { 0.030f, 0.031f, 0.038f }, 0.02f);
                cone(FootR, { 0.115f, 0.062f, -0.004f }, { 0.124f, 0.028f, 0.092f }, 0.033f, 0.019f, 0.025f);
                ellipsoid(FootR, { 0.124f, 0.022f, 0.055f }, { 0.043f, 0.020f, 0.062f }, 0.02f);
                cone(ToesR, { 0.092f, 0.021f, 0.070f }, { 0.079f, 0.0185f, 0.128f }, 0.0175f, 0.0145f, 0.010f);  // the big toe stands apart
                ellipsoid(ToesR, { 0.077f, 0.018f, 0.136f }, { 0.0140f, 0.0135f, 0.0190f }, 0.005f);
                const f32 x[4] = { 0.1115f, 0.1310f, 0.1490f, 0.1650f }, end[4] = { 0.163f, 0.158f, 0.147f, 0.131f }, from[4] = { 0.098f, 0.096f, 0.088f, 0.076f };
                for (u32 i = 0; i < 4; ++i)
                {
                    const f32 r = 0.0102f - 0.0008f * static_cast<f32>(i);
                    cone(ToesR, { x[i], 0.022f, from[i] }, { x[i] + 0.002f * static_cast<f32>(i), 0.0200f, end[i] - 0.022f }, r, r * 0.95f, 0.006f);
                    cone(ToesR, { x[i] + 0.002f * static_cast<f32>(i), 0.0200f, end[i] - 0.022f }, { x[i] + 0.003f * static_cast<f32>(i), 0.0125f, end[i] }, r * 0.95f, r * 0.92f, 0.003f);
                }
            }

            void tail()
            {
                const auto at = [](i32 i) { return kTail[static_cast<usize>(std::clamp(i, 0, 8))]; };
                Vec3 from = kTail[0];
                for (i32 i = 0; i < 8; ++i)
                    for (i32 k = 1; k <= 4; ++k)
                    {
                        const f32 t = static_cast<f32>(k) * 0.25f, at0 = static_cast<f32>(i) + t - 0.25f;
                        const Vec3 a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
                        const Vec3 to = (b * 2.0f + (c - a) * t + (a * 2.0f - b * 5.0f + c * 4.0f - d) * (t * t) + (b * 3.0f - a - c * 3.0f + d) * (t * t * t)) * 0.5f;
                        cone(Tail1 + i, from, to, 0.028f - 0.0021f * at0, 0.028f - 0.0021f * (at0 + 0.25f), i == 0 && k == 1 ? 0.035f : 0.006f);
                        from = to;
                    }
            }

            void head()
            {
                const auto h = [](f32 x, f32 y, f32 z) { return kHead + Vec3{ x, y, z }; };
                ellipsoid(Head, h(0, 0.022f, -0.016f), { 0.0715f, 0.081f, 0.091f }, 0.03f);   // cranium
                ellipsoid(Head, h(0, -0.025f, 0.036f), { 0.054f, 0.066f, 0.056f }, 0.03f);    // face
                ellipsoid(Head, h(0, 0.040f, 0.052f), { 0.050f, 0.034f, 0.030f }, 0.022f);    // forehead
                cone(Head, h(0, 0.0175f, 0.0855f), h(0.030f, 0.0215f, 0.0820f), 0.0118f, 0.0122f, 0.020f);  // brow
                cone(Head, h(0.030f, 0.0215f, 0.0820f), h(0.0535f, 0.0090f, 0.0560f), 0.0122f, 0.0090f, 0.020f);
                ellipsoid(Head, h(0.0430f, -0.0250f, 0.0590f), { 0.0190f, 0.0140f, 0.0190f }, 0.022f);  // cheekbone
                cone(Head, h(0.052f, -0.018f, 0.050f), h(0.066f, -0.012f, 0.010f), 0.0085f, 0.0075f, 0.022f);
                ellipsoid(Head, h(0.0440f, -0.0440f, 0.0300f), { 0.0190f, 0.0300f, 0.0300f }, 0.025f);  // cheek
                ellipsoid(Head, h(0, -0.0500f, 0.0600f), { 0.0420f, 0.0330f, 0.0485f }, 0.022f);  // muzzle
                cone(Jaw, h(0.052f, -0.040f, 0.006f), h(0.043f, -0.066f, 0.022f), 0.0130f, 0.0125f, 0.022f);
                cone(Jaw, h(0.043f, -0.066f, 0.022f), h(0.014f, -0.0840f, 0.070f), 0.0125f, 0.0135f, 0.022f);
                ellipsoid(Jaw, h(0, -0.0760f, 0.0580f), { 0.0350f, 0.0220f, 0.0440f }, 0.018f);
                ellipsoid(Jaw, h(0, -0.0870f, 0.0800f), { 0.0170f, 0.0120f, 0.0140f }, 0.014f);  // chin
                // nose
                cone(Head, h(0, 0.010f, 0.0870f), h(0, -0.016f, 0.0965f), 0.0095f, 0.0105f, 0.014f);
                ellipsoid(Head, h(0, -0.0240f, 0.1035f), { 0.0135f, 0.0088f, 0.0098f }, 0.009f);
                ellipsoid(Head, h(0.0140f, -0.0270f, 0.0985f), { 0.0082f, 0.0068f, 0.0092f }, 0.006f);
                ellipsoid(Head, h(0.0072f, -0.0318f, 0.1085f), { 0.0046f, 0.0036f, 0.0064f }, 0.0030f, { 1, 0.35f, 0 }, { -0.35f, 1, 0 }).cut = true;
                // eyes: a socket, lids around the ball, a slit, room for the ball
                ellipsoid(Head, h(0.0325f, -0.0035f, 0.1010f), { 0.0205f, 0.0150f, 0.0150f }, 0.014f).cut = true;
                ellipsoid(Head, kEye, Vec3{ 1, 1, 1 } * (kEyeRadius + 0.0034f), 0.0080f);
                cone(Head, kEye + Vec3{ -0.0130f, 0.0055f, 0.0090f }, kEye + Vec3{ 0.0020f, 0.0118f, 0.0110f }, 0.0026f, 0.0032f, 0.0070f);   // fold above the lid
                cone(Head, kEye + Vec3{ 0.0020f, 0.0118f, 0.0110f }, kEye + Vec3{ 0.0165f, 0.0050f, 0.0040f }, 0.0032f, 0.0028f, 0.0070f);
                cone(Head, kEye + Vec3{ -0.0100f, -0.0105f, 0.0095f }, kEye + Vec3{ 0.0020f, -0.0140f, 0.0085f }, 0.0024f, 0.0028f, 0.0080f);  // bag below
                cone(Head, kEye + Vec3{ 0.0020f, -0.0140f, 0.0085f }, kEye + Vec3{ 0.0140f, -0.0095f, 0.0035f }, 0.0028f, 0.0022f, 0.0080f);
                ellipsoid(Head, kEye + Vec3{ 0.0004f, -0.0004f, 0.0150f }, { 0.0142f, 0.0076f, 0.0130f }, 0.0030f, { 1, 0.10f, 0 }, { -0.10f, 1, 0 }).cut = true;
                ellipsoid(Head, kEye, Vec3{ 1, 1, 1 } * (kEyeRadius + 0.0002f), 0.0006f).cut = true;
                // mouth
                cone(Head, kHead + kUpper[0], kHead + kUpper[1], 0.0056f, 0.0052f, 0.006f);
                cone(Head, kHead + kUpper[1], kHead + kUpper[2], 0.0052f, 0.0028f, 0.006f);
                cone(Jaw, kHead + kLower[0], kHead + kLower[1], 0.0064f, 0.0057f, 0.006f);
                cone(Jaw, kHead + kLower[1], kHead + kLower[2], 0.0057f, 0.0028f, 0.006f);
                {
                    Prim& slit = ellipsoid(Head, h(0, -0.0621f, 0.0700f), { 0.0345f, 0.0011f, 0.0440f }, 0.0030f);
                    slit.cut = slit.slab = true;
                }
                // ears
                const Vec3 out = Vec3{ 0.78f, 0.0f, -0.50f }.normalized(), up = Vec3{ 0.10f, 1.0f, -0.10f }.normalized();
                ellipsoid(Head, h(0.0800f, 0.000f, -0.010f), { 0.0215f, 0.0300f, 0.0062f }, 0.007f, out, up);
                ellipsoid(Head, h(0.0720f, -0.004f, -0.002f), { 0.0130f, 0.0170f, 0.0100f }, 0.010f);
                ellipsoid(Head, h(0.0850f, 0.001f, -0.0010f), { 0.0128f, 0.0200f, 0.0062f }, 0.0050f, out, up).cut = true;
                ellipsoid(Head, h(0.0765f, -0.006f, 0.0030f), { 0.0050f, 0.0072f, 0.0080f }, 0.003f, out, up).cut = true;
            }

            static constexpr f32 kCell = 0.04f;
            static constexpr u32 kNx = 21, kNy = 44, kNz = 28;
            inline static const Vec3 kLo{ -0.02f, -0.04f, -0.82f };
            [[nodiscard]] const std::vector<u16>* cell(const Vec3& p) const
            {
                const Vec3 q = (p - kLo) * (1.0f / kCell);
                if (q.x < 0 || q.y < 0 || q.z < 0) return nullptr;
                const u32 x = static_cast<u32>(q.x), y = static_cast<u32>(q.y), z = static_cast<u32>(q.z);
                if (x >= kNx || y >= kNy || z >= kNz) return nullptr;
                return &m_lists[(static_cast<usize>(z) * kNy + y) * kNx + x];
            }
            std::vector<Prim> m_prims;
            std::vector<std::vector<u16>> m_lists;
        };

        // ---- surface -----------------------------------------------------------------------
        struct Surface
        {
            std::vector<Vec3> p, n;
            std::vector<u32> tris;  // front faces: cross(p1 - p0, p2 - p0) points outwards
        };

        // Grid lines with a local cell size.
        std::vector<f32> gridLines(f32 lo, f32 hi, const std::function<f32(f32)>& cell)
        {
            std::vector<f32> v{ lo };
            while (v.back() < hi) v.push_back(v.back() + cell(v.back()));
            while ((v.size() - 1) % 8 != 0) v.push_back(v.back() + cell(v.back()));
            return v;
        }

        // Surface nets over blocks of 8^3 cells; only blocks near the surface are sampled.
        Surface meshField(const Field& field, f32 detail)
        {
            const auto fine = [detail](f32 v, f32 lo, f32 hi, f32 inside, f32 outside) {
                const f32 d = (std::max)({ lo - v, v - hi, 0.0f });
                return mix(inside, outside, sat(d / 0.05f)) * detail;
            };
            const auto X = [&](f32 v) { return (std::min)({ fine(std::fabs(v), 0.0f, 0.106f, 0.0021f, 0.0070f), fine(std::fabs(v), 0.0f, 0.048f, 0.0016f, 0.0070f), fine(std::fabs(v), 0.60f, 0.74f, 0.0034f, 0.0070f) }); };
            const auto Y = [&](f32 v) { return (std::min)({ fine(v, 1.425f, 1.66f, 0.0021f, 0.0070f), fine(v, 1.465f, 1.548f, 0.0015f, 0.0070f), fine(v, 0.76f, 0.93f, 0.0036f, 0.0070f), fine(v, -0.02f, 0.05f, 0.0036f, 0.0070f) }); };
            const auto Z = [&](f32 v) { return (std::min)(fine(v, -0.045f, 0.17f, 0.0021f, 0.0070f), fine(v, 0.112f, 0.16f, 0.0016f, 0.0070f)); };
            const std::vector<f32> gx = gridLines(-0.80f, 0.80f, X), gy = gridLines(-0.02f, 1.665f, Y), gz = gridLines(-0.76f, 0.185f, Z);
            const u32 bx = static_cast<u32>(gx.size() / 8), by = static_cast<u32>(gy.size() / 8), bz = static_cast<u32>(gz.size() / 8);
            struct Block { std::vector<f32> d; std::vector<u32> vertex; };
            std::vector<std::unique_ptr<Block>> blocks(static_cast<usize>(bx) * by * bz);
            const auto blockAt = [&](u32 x, u32 y, u32 z) -> std::unique_ptr<Block>& { return blocks[(static_cast<usize>(z) * by + y) * bx + x]; };
            parallelFor(bz * by, [&](u32 row) {
                const u32 z = row / by, y = row % by;
                for (u32 x = 0; x < bx; ++x)
                {
                    const Vec3 lo{ gx[x * 8], gy[y * 8], gz[z * 8] }, hi{ gx[x * 8 + 8], gy[y * 8 + 8], gz[z * 8 + 8] };
                    if (field((lo + hi) * 0.5f) > (hi - lo).length() * 0.5f * 1.25f) continue;
                    auto b = std::make_unique<Block>();
                    b->d.resize(9 * 9 * 9);
                    bool in = false, out = false;
                    for (u32 k = 0; k < 9; ++k)
                        for (u32 j = 0; j < 9; ++j)
                            for (u32 i = 0; i < 9; ++i)
                            {
                                const f32 d = field({ gx[x * 8 + i], gy[y * 8 + j], gz[z * 8 + k] });
                                b->d[(static_cast<usize>(k) * 9 + j) * 9 + i] = d;
                                (d < 0 ? in : out) = true;
                            }
                    if (in && out) blockAt(x, y, z) = std::move(b);
                }
            });

            Surface s;
            for (u32 z = 0; z < bz; ++z)
                for (u32 y = 0; y < by; ++y)
                    for (u32 x = 0; x < bx; ++x)
                    {
                        Block* b = blockAt(x, y, z).get();
                        if (!b) continue;
                        b->vertex.assign(512, kInvalidIndex);
                        for (u32 k = 0; k < 8; ++k)
                            for (u32 j = 0; j < 8; ++j)
                                for (u32 i = 0; i < 8; ++i)
                                {
                                    f32 d[8]; Vec3 c[8]; u32 mask = 0;
                                    for (u32 q = 0; q < 8; ++q)
                                    {
                                        const u32 a = i + (q & 1), e = j + (q >> 1 & 1), f = k + (q >> 2);
                                        d[q] = b->d[(static_cast<usize>(f) * 9 + e) * 9 + a];
                                        c[q] = { gx[x * 8 + a], gy[y * 8 + e], gz[z * 8 + f] };
                                        if (d[q] < 0) mask |= 1u << q;
                                    }
                                    if (mask == 0 || mask == 255) continue;
                                    Vec3 sum{}; u32 n = 0;
                                    for (u32 q = 0; q < 8; ++q)
                                        for (u32 axis = 0; axis < 3; ++axis)
                                        {
                                            const u32 r = q | 1u << axis;
                                            if (r == q || (d[q] < 0) == (d[r] < 0)) continue;
                                            sum += c[q] + (c[r] - c[q]) * (d[q] / (d[q] - d[r])); ++n;
                                        }
                                    b->vertex[(static_cast<usize>(k) * 8 + j) * 8 + i] = static_cast<u32>(s.p.size());
                                    s.p.push_back(sum / static_cast<f32>(n));
                                }
                    }
            const auto vertexAt = [&](u32 i, u32 j, u32 k) -> u32 {
                if (i / 8 >= bx || j / 8 >= by || k / 8 >= bz) return kInvalidIndex;
                const Block* b = blockAt(i / 8, j / 8, k / 8).get();
                return b ? b->vertex[(static_cast<usize>(k % 8) * 8 + j % 8) * 8 + i % 8] : kInvalidIndex;
            };
            std::vector<std::array<u32, 4>> quads;
            for (u32 z = 0; z < bz; ++z)
                for (u32 y = 0; y < by; ++y)
                    for (u32 x = 0; x < bx; ++x)
                    {
                        const Block* b = blockAt(x, y, z).get();
                        if (!b) continue;
                        const auto D = [&](u32 i, u32 j, u32 k) { return b->d[(static_cast<usize>(k) * 9 + j) * 9 + i]; };
                        for (u32 k = 0; k < 8; ++k)
                            for (u32 j = 0; j < 8; ++j)
                                for (u32 i = 0; i < 8; ++i)
                                {
                                    const bool in = D(i, j, k) < 0;
                                    const u32 gi = x * 8 + i, gj = y * 8 + j, gk = z * 8 + k;
                                    const auto quad = [&](u32 a, u32 e, u32 f, u32 g, bool flip) {
                                        if (a == kInvalidIndex || e == kInvalidIndex || f == kInvalidIndex || g == kInvalidIndex) return;
                                        quads.push_back(flip ? std::array<u32, 4>{ a, g, f, e } : std::array<u32, 4>{ a, e, f, g });
                                    };
                                    if (gj > 0 && gk > 0 && in != (D(i + 1, j, k) < 0)) quad(vertexAt(gi, gj - 1, gk - 1), vertexAt(gi, gj, gk - 1), vertexAt(gi, gj, gk), vertexAt(gi, gj - 1, gk), !in);
                                    if (gi > 0 && gk > 0 && in != (D(i, j + 1, k) < 0)) quad(vertexAt(gi - 1, gj, gk - 1), vertexAt(gi - 1, gj, gk), vertexAt(gi, gj, gk), vertexAt(gi, gj, gk - 1), !in);
                                    if (gi > 0 && gj > 0 && in != (D(i, j, k + 1) < 0)) quad(vertexAt(gi - 1, gj - 1, gk), vertexAt(gi, gj - 1, gk), vertexAt(gi, gj, gk), vertexAt(gi - 1, gj, gk), !in);
                                }
                    }
            blocks.clear();

            // Even out the triangles along the surface, then snap to it.
            const u32 count = static_cast<u32>(s.p.size());
            constexpr u32 kChunk = 4096;
            const auto project = [&](u32 steps) {
                parallelFor((count + kChunk - 1) / kChunk, [&](u32 c) {
                    for (u32 i = c * kChunk; i < (std::min)(count, (c + 1) * kChunk); ++i)
                        for (u32 k = 0; k < steps; ++k) s.p[i] -= field.gradient(s.p[i], 0.0004f) * std::clamp(field(s.p[i]), -0.002f, 0.002f);
                });
            };
            project(1);
            for (u32 pass = 0; pass < 4; ++pass)
            {
                std::vector<Vec3> sum(count, Vec3{});
                std::vector<u32> n(count, 0);
                for (const auto& q : quads)
                    for (u32 e = 0; e < 4; ++e)
                    {
                        const u32 a = q[e], b = q[(e + 1) & 3];
                        sum[a] += s.p[b]; ++n[a];
                        sum[b] += s.p[a]; ++n[b];
                    }
                for (u32 i = 0; i < count; ++i) if (n[i]) s.p[i] = mix(s.p[i], sum[i] / static_cast<f32>(n[i]), 0.5f);
                project(pass == 3 ? 3 : 1);
            }
            s.n.resize(count);
            parallelFor((count + kChunk - 1) / kChunk, [&](u32 c) {
                for (u32 i = c * kChunk; i < (std::min)(count, (c + 1) * kChunk); ++i) s.n[i] = field.gradient(s.p[i], 0.0006f);
            });
            s.tris.reserve(quads.size() * 6);
            for (const auto& q : quads)
            {
                const bool other = (s.p[q[0]] - s.p[q[2]]).lengthSq() > (s.p[q[1]] - s.p[q[3]]).lengthSq();
                const u32 t[6] = { q[0], q[1], other ? q[3] : q[2], other ? q[1] : q[0], q[2], q[3] };
                s.tris.insert(s.tris.end(), t, t + 6);
            }
            return s;
        }

        // ---- skin weights ------------------------------------------------------------------
        // The shapes near a vertex pull with exp(-distance): the same blend the surface has. Then smoothed over the mesh.
        std::vector<SkinWeight> skinSurface(const Field& field, const Surface& s)
        {
            const u32 count = static_cast<u32>(s.p.size());
            std::vector<std::array<f32, BoneCount>> w(count), next;
            static const std::vector<u32> steps = [] {
                std::vector<u32> v(static_cast<usize>(BoneCount) * BoneCount);
                for (i32 a = 0; a < BoneCount; ++a) for (i32 b = 0; b < BoneCount; ++b) v[static_cast<usize>(a) * BoneCount + static_cast<usize>(b)] = boneDistance(a, b);
                return v;
            }();
            constexpr u32 kChunk = 2048;
            const auto chunks = [&](auto&& body) { parallelFor((count + kChunk - 1) / kChunk, [&](u32 c) { for (u32 i = c * kChunk; i < (std::min)(count, (c + 1) * kChunk); ++i) body(i); }); };
            chunks([&](u32 v) {
                std::array<f32, BoneCount> d;
                d.fill(1e3f);
                Vec3 p = s.p[v];
                const bool left = p.x < 0;
                p.x = std::fabs(p.x);
                for (const Prim& q : field.prims())
                    if (!q.cut) { const usize b = static_cast<usize>(left ? mirrorBone(q.bone) : q.bone); d[b] = (std::min)(d[b], primDistance(q, p)); }
                usize best = 0;
                for (usize b = 1; b < BoneCount; ++b) if (d[b] < d[best]) best = b;
                const bool finger = (best >= IndexR1 && best <= ThumbR3) || (best >= IndexL1 && best <= ThumbL3), torso = best <= Neck;
                const f32 soft = finger ? 0.0022f : torso ? 0.022f : best >= Tail1 ? 0.008f : best == Head || best == Jaw ? 0.004f : 0.012f;
                w[v].fill(0.0f);
                for (usize b = 0; b < BoneCount; ++b)
                    if (steps[best * BoneCount + b] <= 2 && !(b == EyeR || b == EyeL)) w[v][b] = std::exp(-(std::max)(d[b] - d[best], 0.0f) / soft);
            });
            // neighbours
            std::vector<u32> first(count + 1, 0), list;
            for (const u32 i : s.tris) ++first[i + 1];
            for (u32 i = 0; i < count; ++i) first[i + 1] += first[i];
            list.resize(s.tris.size());
            {
                std::vector<u32> at(first.begin(), first.end() - 1);
                for (usize t = 0; t < s.tris.size(); t += 3) for (usize k = 0; k < 3; ++k) list[at[s.tris[t + k]]++] = s.tris[t + (k + 1) % 3];
            }
            for (auto& a : w) { f32 sum = 0; for (const f32 x : a) sum += x; for (f32& x : a) x /= sum; }
            next = w;
            for (u32 pass = 0; pass < 10; ++pass)
            {
                chunks([&](u32 v) {
                    const u32 n = first[v + 1] - first[v];
                    if (n == 0) return;
                    for (usize b = 0; b < BoneCount; ++b)
                    {
                        f32 sum = 0;
                        for (u32 k = first[v]; k < first[v + 1]; ++k) sum += w[list[k]][b];
                        next[v][b] = mix(w[v][b], sum / static_cast<f32>(n), 0.6f);
                    }
                });
                std::swap(w, next);
            }
            std::vector<SkinWeight> out(count);
            chunks([&](u32 v) {
                std::array<u32, BoneCount> order;
                for (u32 b = 0; b < BoneCount; ++b) order[b] = b;
                std::partial_sort(order.begin(), order.begin() + 4, order.end(), [&](u32 a, u32 b) { return w[v][a] != w[v][b] ? w[v][a] > w[v][b] : a < b; });
                f32 sum = 0;
                for (u32 k = 0; k < 4; ++k) sum += w[v][order[k]];
                for (u32 k = 0; k < 4; ++k) { out[v].joints[k] = order[k]; out[v].weights[k] = w[v][order[k]] / sum; }
            });
            return out;
        }

        // ---- unwrap ------------------------------------------------------------------------
        // Charts are patches that face one of six directions of their limb, projected flat. Everything the textures hold
        // is computed from the position on the body, so the seams do not show.
        constexpr u32 kAtlas = 4096;

        struct Chart { Vec3 u, v; f32 density; Vec2 lo, size, at; };
        struct Unwrapped
        {
            MeshData mesh;
            std::vector<Vec3> positions;  // as mesh.vertices
        };

        u32 regionOf(u32 bone)
        {
            if (bone >= Tail1) return 5;
            if (bone >= ClavL) bone -= kSide;
            if (bone >= ThighR) return bone >= FootR ? 4 : 3;
            if (bone >= HandR) return 2;
            if (bone >= UpperArmR) return 1;
            return bone == Head || bone == Jaw || bone == EyeR || bone == EyeL ? 0u : 6u;
        }

        Unwrapped unwrap(const Surface& s, const std::vector<SkinWeight>& skin)
        {
            const u32 triCount = static_cast<u32>(s.tris.size() / 3);
            const HandFrame hand = handFrame();
            const Vec3 armU = (kWrist - kShoulder).normalized(), armS = Vec3::cross(armU, Vec3{ 0, 0, 1 }).normalized();
            // region x side -> frame
            const auto frame = [&](u32 region, bool left, Vec3 (&axes)[3]) {
                axes[0] = { 1, 0, 0 }; axes[1] = { 0, 1, 0 }; axes[2] = { 0, 0, 1 };
                if (region == 1) { axes[0] = armS; axes[1] = armU; }
                if (region == 2) { axes[0] = hand.s; axes[1] = hand.u; axes[2] = hand.n; }
                if (left) for (Vec3& a : axes) a.x = -a.x;
            };
            // label = region * 12 + side * 6 + direction
            constexpr u32 kLabels = 7 * 12;
            Vec3 toward[kLabels], uAxis[kLabels], vAxis[kLabels];
            for (u32 l = 0; l < kLabels; ++l)
            {
                Vec3 a[3];
                frame(l / 12, l / 6 % 2 != 0, a);
                const u32 d = l % 6, axis = d / 2;
                toward[l] = d % 2 ? -a[axis] : a[axis];
                uAxis[l] = axis == 0 ? a[2] : a[0];
                vAxis[l] = axis == 1 ? a[2] : a[1];
            }
            std::vector<Vec3> normal(triCount);
            std::vector<u32> label(triCount);
            for (u32 t = 0; t < triCount; ++t)
            {
                const u32* i = &s.tris[static_cast<usize>(t) * 3];
                const Vec3 g = Vec3::cross(s.p[i[1]] - s.p[i[0]], s.p[i[2]] - s.p[i[0]]);
                normal[t] = g.lengthSq() > 1e-20f ? g.normalized() : s.n[i[0]];
                const u32 region = regionOf(skin[i[0]].joints[0]);
                const bool left = (region == 1 || region == 2) && s.p[i[0]].x < 0;
                u32 best = region * 12 + (left ? 6 : 0);
                const u32 from = best;
                for (u32 d = 1; d < 6; ++d) if (Vec3::dot(normal[t], toward[from + d]) > Vec3::dot(normal[t], toward[best])) best = from + d;
                label[t] = best;
            }
            // neighbours over edges
            std::vector<u32> beside(static_cast<usize>(triCount) * 3, kInvalidIndex);
            {
                struct Edge { u64 key; u32 slot; };
                std::vector<Edge> edges(beside.size());
                for (u32 k = 0; k < edges.size(); ++k)
                {
                    const u32 a = s.tris[k], b = s.tris[k / 3 * 3 + (k + 1) % 3];
                    edges[k] = { static_cast<u64>((std::min)(a, b)) << 32 | (std::max)(a, b), k };
                }
                std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.key != b.key ? a.key < b.key : a.slot < b.slot; });
                for (usize k = 0; k + 1 < edges.size(); ++k)
                    if (edges[k].key == edges[k + 1].key) { beside[edges[k].slot] = edges[k + 1].slot / 3; beside[edges[k + 1].slot] = edges[k].slot / 3; ++k; }
            }
            for (u32 pass = 0; pass < 14; ++pass)  // straighten the borders
                for (u32 t = 0; t < triCount; ++t)
                {
                    f32 best = -1e9f; u32 pick = label[t];
                    for (u32 k = 0; k < 4; ++k)
                    {
                        const u32 l = k == 3 ? label[t] : beside[static_cast<usize>(t) * 3 + k] == kInvalidIndex ? label[t] : label[beside[static_cast<usize>(t) * 3 + k]];
                        const f32 facing = Vec3::dot(normal[t], toward[l]);
                        if (facing < 0.25f) continue;
                        f32 score = facing;
                        for (u32 j = 0; j < 3; ++j) if (const u32 o = beside[static_cast<usize>(t) * 3 + j]; o != kInvalidIndex && label[o] == l) score += 0.45f;
                        if (score > best) { best = score; pick = l; }
                    }
                    label[t] = pick;
                }
            // connected patches; crumbs join a neighbour
            std::vector<u32> chart(triCount);
            std::vector<u32> chartLabel;
            const auto components = [&] {
                std::fill(chart.begin(), chart.end(), kInvalidIndex);
                chartLabel.clear();
                std::vector<u32> stack, size;
                for (u32 t = 0; t < triCount; ++t)
                {
                    if (chart[t] != kInvalidIndex) continue;
                    const u32 id = static_cast<u32>(chartLabel.size());
                    chartLabel.push_back(label[t]); size.push_back(0);
                    chart[t] = id; stack.push_back(t);
                    while (!stack.empty())
                    {
                        const u32 a = stack.back(); stack.pop_back(); ++size[id];
                        for (u32 k = 0; k < 3; ++k) if (const u32 o = beside[static_cast<usize>(a) * 3 + k]; o != kInvalidIndex && chart[o] == kInvalidIndex && label[o] == label[a]) { chart[o] = id; stack.push_back(o); }
                    }
                }
                return size;
            };
            for (u32 pass = 0; pass < 6; ++pass)
            {
                const std::vector<u32> size = components();
                std::vector<std::array<f32, kLabels>> votes(size.size());
                for (auto& v : votes) v.fill(0.0f);
                for (u32 t = 0; t < triCount; ++t)
                    if (size[chart[t]] < 160)
                        for (u32 k = 0; k < 3; ++k) if (const u32 o = beside[static_cast<usize>(t) * 3 + k]; o != kInvalidIndex && chart[o] != chart[t]) votes[chart[t]][label[o]] += 1.0f + 2.0f * Vec3::dot(normal[t], toward[label[o]]);
                bool changed = false;
                for (u32 t = 0; t < triCount; ++t)
                {
                    if (size[chart[t]] >= 160) continue;
                    const auto& v = votes[chart[t]];
                    const u32 l = static_cast<u32>(std::max_element(v.begin(), v.end()) - v.begin());
                    if (v[l] > 0.0f && l != label[t]) { label[t] = l; changed = true; }
                }
                if (!changed) break;
            }
            (void)components();
            // A patch may still lie over itself when flattened (the ear over the skull behind it). Grow each one again and
            // leave out what would land on taken ground; that becomes a patch of its own.
            {
                constexpr i32 kGrid = 2600;        // wraps around: larger than any patch
                constexpr f32 kPerMetre = 1400.0f;
                std::vector<u32> taken(static_cast<usize>(kGrid) * kGrid, kInvalidIndex), patch(triCount, kInvalidIndex), patchLabel, queue;
                std::vector<usize> cells;
                const auto place = [&](u32 t, u32 id) {
                    const Vec3 u = uAxis[label[t]] * kPerMetre, v = vAxis[label[t]] * kPerMetre;
                    f32 x[3], y[3];
                    for (u32 k = 0; k < 3; ++k) { const Vec3& p = s.p[s.tris[static_cast<usize>(t) * 3 + k]]; x[k] = Vec3::dot(p, u); y[k] = Vec3::dot(p, v); }
                    const f32 det = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
                    if (std::fabs(det) < 1e-9f) return true;
                    cells.clear();
                    for (i32 cy = static_cast<i32>(std::floor((std::min)({ y[0], y[1], y[2] }))); static_cast<f32>(cy) < (std::max)({ y[0], y[1], y[2] }); ++cy)
                        for (i32 cx = static_cast<i32>(std::floor((std::min)({ x[0], x[1], x[2] }))); static_cast<f32>(cx) < (std::max)({ x[0], x[1], x[2] }); ++cx)
                        {
                            const f32 px = static_cast<f32>(cx) + 0.5f - x[0], py = static_cast<f32>(cy) + 0.5f - y[0];
                            const f32 a = (px * (y[2] - y[0]) - (x[2] - x[0]) * py) / det, b = ((x[1] - x[0]) * py - px * (y[1] - y[0])) / det;
                            if (a < 1e-3f || b < 1e-3f || a + b > 0.999f) continue;
                            const usize c = static_cast<usize>((cy % kGrid + kGrid) % kGrid) * kGrid + static_cast<usize>((cx % kGrid + kGrid) % kGrid);
                            if (taken[c] == id) return false;
                            cells.push_back(c);
                        }
                    for (const usize c : cells) taken[c] = id;
                    return true;
                };
                for (u32 seed = 0; seed < triCount; ++seed)
                {
                    if (patch[seed] != kInvalidIndex) continue;
                    const u32 id = static_cast<u32>(patchLabel.size());
                    patchLabel.push_back(label[seed]);
                    (void)place(seed, id);
                    patch[seed] = id;
                    queue.assign(1, seed);
                    for (usize head = 0; head < queue.size(); ++head)
                        for (u32 k = 0; k < 3; ++k)
                        {
                            const u32 o = beside[static_cast<usize>(queue[head]) * 3 + k];
                            if (o == kInvalidIndex || patch[o] != kInvalidIndex || label[o] != label[seed] || !place(o, id)) continue;
                            patch[o] = id;
                            queue.push_back(o);
                        }
                }
                chart = std::move(patch);
                chartLabel = std::move(patchLabel);
            }

            Unwrapped out;
            std::vector<Chart> charts(chartLabel.size());
            for (usize c = 0; c < charts.size(); ++c)
            {
                static constexpr f32 kDensity[7] = { 2.3f, 0.9f, 1.5f, 0.85f, 1.2f, 0.8f, 0.9f };
                const u32 l = chartLabel[c];
                charts[c] = { uAxis[l], vAxis[l], kDensity[l / 12], { 1e9f, 1e9f }, { -1e9f, -1e9f }, {} };
            }
            std::vector<u32> made;  // per output vertex: source vertex
            {
                std::unordered_map<u64, u32> ids;
                ids.reserve(s.p.size() * 5 / 4);
                std::vector<u32> chartOf;
                for (u32 k = 0; k < s.tris.size(); ++k)
                {
                    const u32 v = s.tris[k], c = chart[k / 3];
                    const auto [it, fresh] = ids.try_emplace(static_cast<u64>(c) << 32 | v, static_cast<u32>(made.size()));
                    if (fresh)
                    {
                        made.push_back(v); chartOf.push_back(c);
                        Chart& h = charts[c];
                        const f32 x = Vec3::dot(s.p[v], h.u) * h.density, y = Vec3::dot(s.p[v], h.v) * h.density;
                        h.lo = { (std::min)(h.lo.x, x), (std::min)(h.lo.y, y) }; h.size = { (std::max)(h.size.x, x), (std::max)(h.size.y, y) };
                    }
                    out.mesh.indices.push_back(it->second);
                }
                for (Chart& h : charts) h.size = { h.size.x - h.lo.x, h.size.y - h.lo.y };
                // shelves, the largest scale that fits
                std::vector<u32> order(charts.size());
                for (u32 i = 0; i < order.size(); ++i) order[i] = i;
                std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return charts[a].size.y != charts[b].size.y ? charts[a].size.y > charts[b].size.y : a < b; });
                constexpr f32 kGap = 10.0f / static_cast<f32>(kAtlas);
                const auto place = [&](f32 scale) {
                    // skyline: every chart goes where it ends lowest
                    constexpr u32 kColumns = 512;
                    std::array<f32, kColumns> top;
                    top.fill(kGap);
                    for (const u32 i : order)
                    {
                        const f32 w = charts[i].size.x * scale + kGap, h = charts[i].size.y * scale + kGap;
                        const u32 n = static_cast<u32>(std::ceil(w * kColumns));
                        if (n > kColumns - 1) return false;
                        f32 best = 2.0f; u32 at = 0;
                        for (u32 c = 1; c + n <= kColumns; ++c)
                        {
                            f32 y = 0;
                            for (u32 k = 0; k < n && y < best; ++k) y = (std::max)(y, top[c + k]);
                            if (y < best) { best = y; at = c; }
                        }
                        if (best + h > 1.0f) return false;
                        for (u32 k = 0; k < n; ++k) top[at + k] = best + h;
                        charts[i].at = { static_cast<f32>(at) / kColumns, best };
                    }
                    return true;
                };
                f32 lo = 0.01f, hi = 2.0f;
                for (u32 k = 0; k < 24; ++k) { const f32 m = (lo + hi) * 0.5f; (place(m) ? lo : hi) = m; }
                (void)place(lo);
                out.mesh.vertices.resize(made.size());
                out.mesh.skinWeights.resize(made.size());
                out.positions.resize(made.size());
                for (usize i = 0; i < made.size(); ++i)
                {
                    const Chart& h = charts[chartOf[i]];
                    const Vec3& p = s.p[made[i]];
                    const Vec3& n = s.n[made[i]];
                    Vertex& v = out.mesh.vertices[i];
                    v.position = p; v.normal = n;
                    v.uv = { h.at.x + (Vec3::dot(p, h.u) * h.density - h.lo.x) * lo, h.at.y + (Vec3::dot(p, h.v) * h.density - h.lo.y) * lo };
                    Vec3 t = h.u - n * Vec3::dot(h.u, n);
                    t = t.lengthSq() > 1e-6f ? t.normalized() : Vec3::cross(n, h.v).normalized();
                    v.tangent = Vec4(t, Vec3::dot(Vec3::cross(n, t), h.v) < 0.0f ? -1.0f : 1.0f);
                    out.mesh.skinWeights[i] = skin[made[i]];
                    out.positions[i] = p;
                }
            }
            return out;
        }

        // ---- textures ----------------------------------------------------------------------
        struct SkinTexel { u8 color[3]{ 150, 120, 108 }, roughness{ 128 }, cavity{ 255 }, thickness{ 255 }, nx{ 128 }, ny{ 128 }; };

        u8 unorm8(f32 v) { return static_cast<u8>(sat(v) * 255.0f + 0.5f); }
        u8 srgb8(f32 v) { v = sat(v); return unorm8(v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f); }

        // 1 = bare face skin, 0 = under fur (q: head space, x >= 0).
        f32 bareFace(const Vec3& p)
        {
            const Vec3 q = p - kHead;
            const Vec3 e{ q.x / 0.060f, (q.y + 0.022f) / 0.066f, (q.z - 0.085f) / 0.066f };
            const f32 face = smooth(1.16f, 0.86f, e.length() + 0.07f * (noise3(p * 95.0f, 71) - 0.5f));
            const f32 ear = smooth(0.070f, 0.078f, q.x) * smooth(0.055f, 0.040f, std::fabs(q.y)) * smooth(-0.045f, -0.030f, q.z);
            return (std::max)(face, ear * 0.9f);
        }
        // Palms and soles.
        f32 barePalm(const Vec3& p, const Vec3& n)
        {
            static const HandFrame h = handFrame();
            const Vec3 d = p - kWrist;
            const f32 hand = smooth(0.002f, 0.020f, Vec3::dot(d, h.u)) * smooth(0.12f, 0.06f, std::fabs(d.z)) * (p.y > 0.5f ? 1.0f : 0.0f);
            const f32 fingers = smooth(0.105f, 0.118f, Vec3::dot(d, h.u)) * hand;
            return (std::max)((std::max)(hand * smooth(-0.15f, 0.25f, Vec3::dot(n, h.n)), fingers), smooth(0.045f, 0.018f, p.y) * smooth(0.25f, -0.2f, n.y));
        }

        // Relief finer than the field, in metres.
        f32 skinRelief(const Vec3& p, const Vec3& q)
        {
            // q = head space, x >= 0
            f32 h = (fbm3(p * 160.0f, 11, 3) - 0.5f) * 0.00045f;
            const f32 inHead = smooth(-0.115f, -0.095f, q.y);
            if (inHead > 0.0f)
            {
                const f32 warp = (fbm3(p * 55.0f, 21, 2) - 0.5f);
                const auto fold = [](f32 v) { const f32 s = 0.5f + 0.5f * std::cos(v * kTwoPi); return s * s * s; };  // narrow valleys
                // forehead lines, frown lines between the brows
                const f32 brow = smooth(0.026f, 0.036f, q.y) * smooth(0.074f, 0.056f, q.y) * smooth(0.055f, 0.035f, q.x) * smooth(0.03f, 0.05f, q.z);
                h -= fold(q.y / 0.0092f + warp * 1.1f + q.x * q.x * 60.0f) * brow * 0.00075f;
                const f32 frown = smooth(0.016f, 0.008f, q.x) * smooth(0.002f, 0.012f, q.y) * smooth(0.040f, 0.026f, q.y) * smooth(0.06f, 0.08f, q.z);
                h -= fold(q.x / 0.0075f + 0.5f + warp * 0.5f) * frown * 0.0008f;
                // around the eyes: crow's feet and rings under the lid
                const Vec3 e = p.x >= 0 ? p - kEye : Vec3{ -p.x, p.y, p.z } - kEye;
                const f32 re = std::sqrt(e.x * e.x + e.y * e.y), ae = std::atan2(e.y, e.x);
                const f32 around = smooth(0.0140f, 0.0175f, re) * smooth(0.034f, 0.022f, re) * smooth(-0.004f, 0.004f, e.z);
                h -= fold(re / 0.0034f + warp * 1.0f) * around * smooth(0.25f, -0.25f, std::sin(ae)) * 0.00038f;
                h -= fold(ae * 3.4f + warp * 0.8f) * around * smooth(0.55f, 0.85f, std::cos(ae)) * 0.00045f;
                // lips: fine upright creases
                const f32 lip = Field::lips(q);
                h -= fold((q.x + warp * 0.0060f) / 0.0027f + noise3(p * 210.0f, 35) * 0.9f) * smooth(0.0018f, 0.0002f, lip) * (0.25f + 0.75f * noise3(p * 320.0f, 36)) * 0.00020f;
                // fold from the nose to the mouth, creases of the muzzle
                const Vec3 a{ 0.0235f, -0.0215f, 0 }, b{ 0.0435f, -0.0600f, 0 };
                const Vec3 ab = b - a, ap = Vec3{ q.x, q.y, 0 } - a;
                const f32 t = sat(Vec3::dot(ap, ab) / ab.lengthSq()), away = (ap - ab * t).length() + warp * 0.0010f;
                h -= std::exp(-away * away / (2.0f * 0.0016f * 0.0016f)) * smooth(0.02f, 0.05f, q.z) * smooth(0.0f, 0.2f, t) * 0.0013f;
                const f32 muzzle = smooth(-0.020f, -0.034f, q.y) * smooth(0.0010f, 0.0060f, lip) * smooth(0.045f, 0.065f, q.z);
                h -= fold(q.x / 0.0064f + warp * 3.4f + q.y * 34.0f) * muzzle * sat(noise3(p * 130.0f, 34) * 2.2f - 0.7f) * 0.00020f;
                h += (noise3(p * 700.0f, 31) - 0.5f) * 0.00016f * inHead;
            }
            else
            {
                const f32 base = h;
                h += (noise3(p * 420.0f, 33) - 0.5f) * 0.00022f;
                const f32 neck = smooth(1.30f, 1.36f, p.y) * smooth(1.46f, 1.42f, p.y);
                h -= std::pow(0.5f + 0.5f * std::cos((p.y / 0.017f + (fbm3(p * 30.0f, 41, 2) - 0.5f) * 1.5f) * kTwoPi), 4.0f) * neck * 0.0007f;
                // palms: a net of lines
                const Vec3 m = p.x >= 0 ? p : Vec3{ -p.x, p.y, p.z };
                static const HandFrame hf = handFrame();
                const f32 palm = smooth(0.0f, 0.02f, Vec3::dot(m - kWrist, hf.u)) * smooth(-0.002f, 0.006f, Vec3::dot(m - kWrist, hf.n)) * (p.y > 0.5f ? 1.0f : 0.0f);
                if (palm > 0.0f)
                {
                    const f32 c = 1.0f - std::fabs(fbm3(p * 85.0f, 51, 2) * 2.0f - 1.0f);
                    h -= std::pow(c, 7.0f) * palm * 0.00035f;
                }
                h = mix(base, h, smooth(-0.115f, -0.135f, q.y));  // meets the head without a step
            }
            return h;
        }

        std::vector<SkinTexel> bakeSkin(const Field& field, const Unwrapped& u, u32 size)
        {
            // which triangle covers a texel
            std::vector<u32> owner(static_cast<usize>(size) * size, kInvalidIndex);
            const f32 fs = static_cast<f32>(size);
            const u32 triCount = static_cast<u32>(u.mesh.indices.size() / 3);
            const auto corner = [&](u32 t, u32 k) -> const Vertex& { return u.mesh.vertices[u.mesh.indices[static_cast<usize>(t) * 3 + k]]; };
            const auto barycentric = [&](u32 t, f32 x, f32 y, f32 (&w)[3]) {
                const Vec2 a = corner(t, 0).uv, b = corner(t, 1).uv, c = corner(t, 2).uv;
                const f32 ax = a.x * fs, ay = a.y * fs, bxx = b.x * fs - ax, byy = b.y * fs - ay, cx = c.x * fs - ax, cy = c.y * fs - ay, det = bxx * cy - cx * byy;
                if (std::fabs(det) < 1e-12f) return false;
                w[1] = ((x - ax) * cy - cx * (y - ay)) / det; w[2] = (bxx * (y - ay) - (x - ax) * byy) / det; w[0] = 1.0f - w[1] - w[2];
                return true;
            };
            for (u32 t = 0; t < triCount; ++t)
            {
                const Vec2 a = corner(t, 0).uv, b = corner(t, 1).uv, c = corner(t, 2).uv;
                const i32 x0 = static_cast<i32>((std::min)({ a.x, b.x, c.x }) * fs - 0.5f), x1 = static_cast<i32>((std::max)({ a.x, b.x, c.x }) * fs + 0.5f);
                const i32 y0 = static_cast<i32>((std::min)({ a.y, b.y, c.y }) * fs - 0.5f), y1 = static_cast<i32>((std::max)({ a.y, b.y, c.y }) * fs + 0.5f);
                for (i32 y = (std::max)(y0, 0); y <= (std::min)(y1, static_cast<i32>(size) - 1); ++y)
                    for (i32 x = (std::max)(x0, 0); x <= (std::min)(x1, static_cast<i32>(size) - 1); ++x)
                    {
                        f32 w[3];
                        if (barycentric(t, static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f, w) && w[0] >= -1e-4f && w[1] >= -1e-4f && w[2] >= -1e-4f) owner[static_cast<usize>(y) * size + static_cast<usize>(x)] = t;
                    }
            }
            std::vector<SkinTexel> out(static_cast<usize>(size) * size);
            static const HandFrame hand = handFrame();
            static const std::array<Finger, 5> finger = fingers();
            parallelFor(size, [&](u32 y) {
                for (u32 x = 0; x < size; ++x)
                {
                    const u32 t = owner[static_cast<usize>(y) * size + x];
                    if (t == kInvalidIndex) continue;
                    f32 w[3];
                    if (!barycentric(t, static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f, w)) continue;
                    const Vertex &a = corner(t, 0), &b = corner(t, 1), &c = corner(t, 2);
                    Vec3 p = a.position * w[0] + b.position * w[1] + c.position * w[2];
                    const Vec3 N = (a.normal * w[0] + b.normal * w[1] + c.normal * w[2]).normalized();
                    Vec3 T = a.tangent.xyz() * w[0] + b.tangent.xyz() * w[1] + c.tangent.xyz() * w[2];
                    T = (T - N * Vec3::dot(N, T)).normalized();
                    const Vec3 B = Vec3::cross(N, T) * (a.tangent.w < 0.0f ? -1.0f : 1.0f);
                    p -= N * std::clamp(field(p), -0.0015f, 0.0015f);
                    const Vec3 n = field.gradient(p, 0.0004f);
                    const Vec3 m = p.x >= 0 ? p : Vec3{ -p.x, p.y, p.z }, mn = p.x >= 0 ? n : Vec3{ -n.x, n.y, n.z };
                    const auto relief = [&](const Vec3& at) { return skinRelief(at, Vec3{ std::fabs(at.x), at.y, at.z } - kHead); };
                    constexpr f32 kE = 0.00022f;
                    const f32 h0 = relief(p), hx = (relief(p + T * kE) - h0) / kE, hy = (relief(p + B * kE) - h0) / kE;
                    const Vec3 bumped = (n - T * hx - B * hy).normalized();
                    SkinTexel& o = out[static_cast<usize>(y) * size + x];
                    const Vec3 local = Vec3{ Vec3::dot(bumped, T), Vec3::dot(bumped, B), (std::max)(Vec3::dot(bumped, N), 0.05f) }.normalized();
                    o.nx = unorm8(local.x * 0.5f + 0.5f); o.ny = unorm8(local.y * 0.5f + 0.5f);

                    // cavities: how much of the space just above the skin is open, at three sizes
                    f32 open = 1.0f;
                    for (const f32 r : { 0.003f, 0.008f, 0.020f }) open -= sat((r - field(p + n * r)) / r) * 0.36f;
                    const f32 crease = sat(-h0 / 0.0010f);
                    const f32 cavity = sat(open) * (1.0f - 0.55f * crease);
                    o.cavity = unorm8(cavity);

                    // thickness: march through the body
                    f32 deep = 0.002f;
                    for (u32 k = 0; k < 14; ++k)
                    {
                        const f32 d = -field(p - n * deep);
                        if (d < 0.0004f || deep > 0.2f) break;
                        deep += (std::max)(d, 0.0015f);
                    }
                    o.thickness = unorm8(deep / 0.20f);

                    // ---- colour (linear) ----
                    const Vec3 q = m - kHead;
                    const f32 bare = bareFace(m), palm = barePalm(m, mn), blotch = fbm3(p * 38.0f, 61, 4), fleck = noise3(p * 900.0f, 62), veins = fbm3(p * 120.0f, 63, 3);
                    Vec3 skin{ 0.350f, 0.190f, 0.130f };                                   // the face
                    skin = mix(skin, Vec3{ 0.400f, 0.178f, 0.130f }, sat((blotch - 0.45f) * 3.0f) * 0.75f);
                    skin = mix(skin, Vec3{ 0.240f, 0.120f, 0.082f }, sat((0.46f - blotch) * 3.5f) * 0.55f);
                    skin = skin * (0.93f + 0.14f * fleck);
                    f32 rough = 0.50f + 0.10f * (veins - 0.5f);
                    const f32 inHead = smooth(-0.115f, -0.095f, q.y);
                    if (inHead > 0.0f)
                    {
                        const auto spot = [&](f32 sx, f32 sy, f32 sz, f32 r) { const Vec3 d{ q.x - sx, q.y - sy, q.z - sz }; return std::exp(-d.lengthSq() / (r * r)); };
                        const Vec3 e = m - kEye;
                        const f32 re = e.length(), socket = smooth(0.032f, 0.018f, re), rim = smooth(0.0208f, 0.0186f, re) * smooth(0.0030f, 0.0085f, e.z);
                        const f32 red = sat(spot(0.0f, -0.024f, 0.106f, 0.017f) + 0.8f * spot(0.042f, -0.024f, 0.070f, 0.024f) + 0.6f * spot(0.085f, 0.0f, -0.01f, 0.03f) + 0.35f * spot(0.0f, -0.088f, 0.09f, 0.018f));
                        skin = mix(skin, Vec3{ 0.430f, 0.150f, 0.108f }, red * 0.60f);
                        skin = mix(skin, Vec3{ 0.220f, 0.098f, 0.078f }, socket * 0.60f);
                        skin = mix(skin, Vec3{ 0.240f, 0.078f, 0.062f }, rim * 0.85f);
                        const f32 lip = Field::lips(q), onLip = smooth(0.0022f, 0.0002f, lip + (noise3(p * 260.0f, 64) - 0.5f) * 0.0012f);
                        skin = mix(skin, Vec3{ 0.275f, 0.098f, 0.084f } * (0.85f + 0.3f * veins), onLip * 0.85f);
                        const f32 inside = smooth(-0.0640f, -0.0634f, q.y) * smooth(-0.0602f, -0.0608f, q.y) * smooth(0.106f, 0.098f, q.z) * smooth(0.040f, 0.034f, q.x);
                        skin = mix(skin, Vec3{ 0.10f, 0.020f, 0.016f }, inside);
                        // sebum: forehead, nose and lips shine more
                        rough = mix(rough, 0.36f, sat(spot(0.0f, -0.018f, 0.104f, 0.018f) + 0.6f * spot(0.0f, 0.046f, 0.085f, 0.030f)));
                        rough = mix(rough, 0.33f, onLip); rough = mix(rough, 0.24f, rim);
                        // freckles
                        const f32 f = noise3(p * 640.0f, 65);
                        skin = skin * (1.0f - 0.22f * smooth(0.72f, 0.92f, f) * smooth(0.42f, 0.70f, noise3(p * 45.0f, 66)));
                    }
                    // under the fur: darker, greyer; palms and soles leathery
                    const Vec3 under = mix(Vec3{ 0.120f, 0.072f, 0.050f }, Vec3{ 0.185f, 0.115f, 0.080f }, sat(blotch * 1.6f - 0.3f)) * mix(1.0f, 1.25f, smooth(0.0f, 0.6f, n.z) * smooth(0.10f, 0.05f, m.x) * smooth(0.88f, 0.95f, p.y) * smooth(1.40f, 1.32f, p.y));
                    const Vec3 leather = mix(Vec3{ 0.155f, 0.085f, 0.062f }, Vec3{ 0.250f, 0.140f, 0.105f }, blotch);
                    Vec3 color = mix(under, skin, inHead > 0.0f ? bare : 0.0f);
                    color = mix(color, leather, palm);
                    rough = mix(mix(0.60f, rough, inHead > 0.0f ? bare : 0.0f), 0.46f, palm);
                    // nails
                    if (m.y > 0.5f && palm > 0.0f)
                        for (const Finger& f : finger)
                        {
                            const Vec3 along = (f.p[3] - f.p[2]).normalized(), d = m - (f.p[3] - along * 0.0015f);
                            const f32 l = Vec3::dot(d, along) / 0.0078f, side = Vec3::dot(d, hand.s) / (f.r[3] * 0.80f), up = -Vec3::dot(mn, hand.n);
                            const f32 nail = smooth(1.04f, 0.94f, std::sqrt(l * l + side * side)) * smooth(0.25f, 0.45f, up);
                            color = mix(color, Vec3{ 0.120f, 0.078f, 0.060f }, nail); rough = mix(rough, 0.27f, nail);
                        }
                    color = color * mix(0.72f, 1.0f, cavity);
                    o.color[0] = srgb8(color.x); o.color[1] = srgb8(color.y); o.color[2] = srgb8(color.z);
                    o.roughness = unorm8(std::clamp(rough + 0.14f * crease, 0.2f, 0.9f));
                }
            });
            // grow the charts into the gaps
            for (u32 pass = 0; pass < 5; ++pass)
            {
                std::vector<std::pair<u32, u32>> fill;
                for (u32 y = 0; y < size; ++y)
                    for (u32 x = 0; x < size; ++x)
                    {
                        if (owner[static_cast<usize>(y) * size + x] != kInvalidIndex) continue;
                        for (const auto& [dx, dy] : { std::pair{ -1, 0 }, std::pair{ 1, 0 }, std::pair{ 0, -1 }, std::pair{ 0, 1 } })
                        {
                            const i32 sx = static_cast<i32>(x) + dx, sy = static_cast<i32>(y) + dy;
                            if (sx < 0 || sy < 0 || sx >= static_cast<i32>(size) || sy >= static_cast<i32>(size)) continue;
                            const u32 from = static_cast<u32>(sy) * size + static_cast<u32>(sx);
                            if (owner[from] != kInvalidIndex) { fill.emplace_back(y * size + x, from); break; }
                        }
                    }
                for (const auto& [to, from] : fill) { out[to] = out[from]; owner[to] = 0; }
            }
            return out;
        }

        // Fine skin pattern, tiled over the charts: pores and the small polygons between furrows. Height in 0 .. 1.
        f32 microHeight(f32 x, f32 y)
        {
            constexpr i32 kCells = 34;
            const f32 gx = x * kCells, gy = y * kCells;
            const i32 ix = static_cast<i32>(std::floor(gx)), iy = static_cast<i32>(std::floor(gy));
            const auto wrap = [](i32 v) { return ((v % kCells) + kCells) % kCells; };
            f32 f1 = 9, f2 = 9, pore = 9;
            for (i32 dy = -1; dy <= 1; ++dy)
                for (i32 dx = -1; dx <= 1; ++dx)
                {
                    const i32 cx = wrap(ix + dx), cy = wrap(iy + dy);
                    const f32 px = static_cast<f32>(ix + dx) + 0.12f + 0.76f * hash3(cx, cy, 1, 81), py = static_cast<f32>(iy + dy) + 0.12f + 0.76f * hash3(cx, cy, 2, 81);
                    const f32 d = std::sqrt((gx - px) * (gx - px) + (gy - py) * (gy - py));
                    if (d < f1) { f2 = f1; f1 = d; } else if (d < f2) f2 = d;
                    if (hash3(cx, cy, 3, 81) > 0.62f)
                    {
                        const f32 qx = px + 0.42f, qy = py + 0.18f, r = std::sqrt((gx - qx) * (gx - qx) + (gy - qy) * (gy - qy));
                        pore = (std::min)(pore, r / (0.13f + 0.13f * hash3(cx, cy, 4, 81)));
                    }
                }
            const f32 plate = smooth(0.0f, 0.34f, f2 - f1);
            return sat(0.25f + 0.60f * plate - 0.55f * std::exp(-pore * pore));
        }

        // T13.5: plain weave, 16 x 16 threads to a tile. Height in 0 .. 1; `tone` = how much light the gaps swallow.
        f32 weave(f32 x, f32 y, f32& tone)
        {
            constexpr i32 kThreads = 16;
            const auto wrap = [](i32 v) { return ((v % kThreads) + kThreads) % kThreads; };
            const f32 gx = x * kThreads, gy = y * kThreads;
            const i32 ix = static_cast<i32>(std::floor(gx)), iy = static_cast<i32>(std::floor(gy));
            const f32 fx = gx - static_cast<f32>(ix) - 0.5f, fy = gy - static_cast<f32>(iy) - 0.5f;
            const bool warp = ((ix + iy) & 1) != 0;
            const f32 across = warp ? fx : fy, along = warp ? fy : fx;
            const f32 thick = 0.82f + 0.18f * hash3(warp ? wrap(ix) : -1, warp ? -1 : wrap(iy), 5, 91);
            const f32 round = std::sqrt(sat(1.0f - 4.0f * across * across * 0.92f / (thick * thick)));
            const f32 h = round * std::cos(along * kPi * 0.92f);
            tone = 0.62f + 0.38f * h * (0.86f + 0.14f * hash3(wrap(ix), wrap(iy), 6, 91));
            return h;
        }
        u64 makeClothMaterial(AssetDatabase& assets, const char* path, const char* name, const Vec3& color, const Vec3& sheen)
        {
            constexpr u32 kSize = 256;
            const auto texture = [&](const char* what, TextureKind kind, bool relief) {
                return assets.addTextureSource(std::format("generated://cloth/{}", what), std::format("Cloth {}", what), kind, 1, [relief](std::vector<u8>& rgba, u32& w, u32& h) {
                    w = h = kSize;
                    rgba.resize(static_cast<usize>(kSize) * kSize * 4);
                    for (u32 y = 0; y < kSize; ++y)
                        for (u32 x = 0; x < kSize; ++x)
                        {
                            f32 tone = 0.0f, unused = 0.0f;
                            const auto at = [&](f32 dx, f32 dy, f32& t) { return weave((static_cast<f32>(x) + 0.5f + dx) / kSize, (static_cast<f32>(y) + 0.5f + dy) / kSize, t); };
                            (void)at(0, 0, tone);
                            const Vec3 n = Vec3{ (at(-1, 0, unused) - at(1, 0, unused)) * 1.5f, (at(0, -1, unused) - at(0, 1, unused)) * 1.5f, 1.0f }.normalized();
                            const Vec3 c = relief ? n * 0.5f + Vec3{ 0.5f, 0.5f, 0.5f } : Vec3{ tone, tone, tone };
                            u8* o = &rgba[(static_cast<usize>(y) * kSize + x) * 4];
                            o[0] = unorm8(c.x); o[1] = unorm8(c.y); o[2] = unorm8(c.z); o[3] = 255;
                        }
                    return true;
                });
            };
            MaterialAsset m{};
            m.name                = name;
            m.baseColor           = color;
            m.metallic            = 0.0f;
            m.roughness           = 0.85f;
            m.shadingModel        = ShadingModel::Cloth;
            m.sheenColor          = sheen;
            m.sheenRoughness      = 0.45f;
            m.uvScale             = 24.0f;
            m.baseColorTexture.id = texture("Weave", TextureKind::Color, false);
            m.normalTexture.id    = texture("Weave Relief", TextureKind::Normal, true);
            return assets.addMaterial(path, std::move(m));
        }

        // ---- T13.6: expressions ------------------------------------------------------------
        // Each says how far a place of the face moves. q: head space. All of it is written for the side x >= 0.
        f32 bell(const Vec3& q, const Vec3& c, const Vec3& r) { const Vec3 d = (q - c) / r; return std::exp(-d.lengthSq()); }

        // The lids slide over the ball: turns about its centre. 1 = shut, below 0 = wide open.
        Vec3 lids(const Vec3& q, f32 upper, f32 lower)
        {
            const Vec3 e = q + kHead - kEye;
            const f32 near01 = smooth(0.0280f, 0.0215f, e.length());
            if (near01 <= 0.0f || e.z <= 0.0f) return {};
            constexpr f32 kDeg = kPi / 180.0f, kLid = kEyeRadius + 0.0034f;
            // The slit between the lids: an ellipse, a little higher outside (see head()).
            const f32 u = std::clamp(e.x / 0.0142f, -1.0f, 1.0f), open = std::sqrt(1.0f - u * u), mid = 0.10f * e.x - 0.0004f;
            const auto angle = [&](f32 y) { return std::atan2(y, std::sqrt((std::max)(kLid * kLid - e.x * e.x - y * y, 1e-6f))); };
            const f32 at = std::atan2(e.y, e.z), rho = std::sqrt(e.y * e.y + e.z * e.z), meet = angle(mid - 0.0035f * open);
            const f32 top = angle(mid + 0.0076f * open), bottom = angle(mid - 0.0076f * open);
            const f32 turn = at > angle(mid) ? (meet - 7.0f * kDeg * open - top) * upper * smooth(82.0f * kDeg, top, at)
                                             : (meet + 4.0f * kDeg * open - bottom) * lower * smooth(-70.0f * kDeg, bottom, at);
            const f32 to = at + turn * near01, over = rho * (at > angle(mid) ? 1.0f + 0.035f * (std::max)(upper, 0.0f) * open * near01 * smooth(82.0f * kDeg, top, at) : 1.0f);  // the upper one lies on top
            return { 0.0f, over * std::sin(to) - e.y, over * std::cos(to) - e.z };
        }

        // 0 = goes with the skull, 1 = with the jaw. In the middle of the mouth the lips part, in its corners they hang together.
        f32 withJaw(const Vec3& q)
        {
            const f32 inside = smooth(0.0345f, 0.0140f, q.x) * smooth(0.020f, 0.032f, q.z);
            return mix(smooth(-0.040f, -0.084f, q.y), q.y < -0.0621f ? 1.0f : 0.0f, inside) * smooth(-0.005f, 0.035f, q.z) * smooth(-0.135f, -0.100f, q.y);
        }

        const Vec3 kCorner{ 0.0355f, -0.0610f, 0.0820f };  // of the mouth

        struct Expression { const char* name; i32 side; Vec3 (*move)(const Vec3& q); };  // side: +1 right, -1 left, 0 both
        constexpr Expression kExpressions[] = {
            { "Blink R", 1, [](const Vec3& q) { return lids(q, 1.0f, 1.0f); } },
            { "Blink L", -1, [](const Vec3& q) { return lids(q, 1.0f, 1.0f); } },
            { "Squint", 0, [](const Vec3& q) { return lids(q, 0.30f, 0.75f) + Vec3{ 0.0f, 0.0030f, 0.0015f } * bell(q, { 0.040f, -0.030f, 0.066f }, { 0.018f, 0.012f, 0.022f }); } },
            { "Brow Up", 0, [](const Vec3& q) {
                const f32 w = smooth(0.066f, 0.036f, q.x) * bell(q, { q.x, 0.0205f, q.z }, { 1.0f, 0.0170f, 1.0f }) * smooth(0.015f, 0.050f, q.z);
                return lids(q, -0.22f, 0.0f) + Vec3{ 0.0f, 0.0080f, -0.0012f } * w; } },
            { "Brow Down", 0, [](const Vec3& q) {
                return lids(q, 0.26f, 0.12f) + Vec3{ -0.0024f * smooth(0.0f, 0.010f, q.x), -0.0068f, 0.0016f } * bell(q, { 0.014f, 0.0190f, 0.0880f }, { 0.017f, 0.0135f, 0.026f })
                     + Vec3{ -0.0010f * smooth(0.0f, 0.010f, q.x), -0.0036f, 0.0f } * bell(q, { 0.038f, 0.0200f, 0.0780f }, { 0.016f, 0.0130f, 0.026f }); } },
            { "Smile", 0, [](const Vec3& q) {
                return Vec3{ 0.0070f, 0.0080f, -0.0035f } * bell(q, kCorner, { 0.0170f, 0.0170f, 0.0240f }) + Vec3{ 0.0020f, 0.0050f, 0.0035f } * bell(q, { 0.0440f, -0.0320f, 0.0600f }, { 0.018f, 0.0150f, 0.024f })
                     + lids(q, 0.0f, 0.30f); } },
            { "Frown", 0, [](const Vec3& q) { return Vec3{ 0.0012f, -0.0082f, -0.0010f } * bell(q, kCorner, { 0.0150f, 0.0180f, 0.0240f }) + Vec3{ 0.0f, 0.0036f, 0.0f } * bell(q, { 0.009f, 0.0210f, 0.0900f }, { 0.012f, 0.012f, 0.026f }); } },
            { "Snarl", 0, [](const Vec3& q) {
                return Vec3{ 0.0010f, 0.0085f, 0.0008f } * (bell(q, { 0.0190f, -0.0540f, 0.0990f }, { 0.0135f, 0.0130f, 0.0220f }) * (1.0f - withJaw(q))) + Vec3{ 0.0020f, 0.0040f, -0.0012f } * bell(q, { 0.0150f, -0.0260f, 0.0980f }, { 0.0095f, 0.0100f, 0.0140f })
                     + Vec3{ 0.0f, 0.0022f, 0.0024f } * bell(q, { 0.0120f, -0.0050f, 0.0900f }, { 0.0090f, 0.0080f, 0.0160f }) + lids(q, 0.10f, 0.25f); } },
            { "Jaw Open", 0, [](const Vec3& q) {
                constexpr f32 a = 13.0f * kPi / 180.0f;
                const f32 y = q.y + 0.0280f, z = q.z - 0.0020f, s = std::sin(a), c = std::cos(a);
                return Vec3{ 0.0f, y * c - z * s - y, y * s + z * c - z } * withJaw(q); } },
            { "Pucker", 0, [](const Vec3& q) {
                const f32 w = bell(q, { 0.0f, -0.0620f, 0.0950f }, { 0.0400f, 0.0230f, 0.0360f });
                return Vec3{ -0.40f * q.x, 0.16f * (q.y + 0.0621f), 0.0085f } * w; } },
            { "Wide", 0, [](const Vec3& q) { return Vec3{ 0.0070f, 0.0008f, -0.0040f } * bell(q, kCorner, { 0.0190f, 0.0150f, 0.0260f }); } },
        };

        void addExpressions(MeshData& m)
        {
            for (const Expression& x : kExpressions)
            {
                MorphTarget t{ x.name, {} };
                for (u32 v = 0; v < m.vertices.size(); ++v)
                {
                    Vec3 q = m.vertices[v].position - kHead;
                    if (q.lengthSq() > 0.16f * 0.16f || q.x * static_cast<f32>(x.side) < 0.0f) continue;
                    const bool left = q.x < 0.0f;
                    q.x = std::fabs(q.x);
                    Vec3 d = x.move(q);
                    if (left) d.x = -d.x;
                    if (d.lengthSq() > 2.5e-9f) t.deltas.push_back({ v, d, {} });  // 0.05 mm
                }
                m.morphs.push_back(std::move(t));
            }
            computeMorphNormals(m);
        }

        const Unwrapped& creatureBody()
        {
            static const Unwrapped body = [] {
                const auto t0 = std::chrono::steady_clock::now();
                const Field& f = Field::get();
                const Surface s = meshField(f, 1.0f);
                Unwrapped u = unwrap(s, skinSurface(f, s));
                addExpressions(u.mesh);
                makeSkinnedLods(u.mesh);  // T13.7
                for (usize i = 0; i < u.positions.size() && i < u.mesh.vertices.size(); ++i) u.positions[i] = u.mesh.vertices[i].position;
                ACH_LOG_INFO("Creature", "Body: {} triangles, {} vertices, {} bones, made in {:.0f} ms.", u.mesh.indices.size() / 3, u.mesh.vertices.size(), static_cast<i32>(BoneCount),
                    std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count());
                return u;
            }();
            return body;
        }

        // Textures are cooked once and kept in the derived data cache: raise this when anything above changes.
        constexpr u64 kVersion = 5;

        u64 makeSkinMaterial(AssetDatabase& assets)
        {
            std::vector<SkinTexel> texels;
            const auto texture = [&](const char* what, TextureKind kind, auto&& write) {
                return assets.addTextureSource(std::format("generated://creature/skin/{}", what), std::format("Creature Skin {}", what), kind, kVersion, [&](std::vector<u8>& rgba, u32& w, u32& h) {
                    if (texels.empty())
                    {
                        const auto t0 = std::chrono::steady_clock::now();
                        texels = bakeSkin(Field::get(), creatureBody(), kAtlas);
                        ACH_LOG_INFO("Creature", "Skin textures: {0} x {0}, baked in {1:.0f} ms.", kAtlas, std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    }
                    w = h = kAtlas;
                    rgba.resize(texels.size() * 4);
                    parallelFor(kAtlas, [&](u32 y) { for (u32 x = 0; x < kAtlas; ++x) { const usize i = static_cast<usize>(y) * kAtlas + x; write(texels[i], &rgba[i * 4]); } });
                    return true;
                });
            };
            MaterialAsset m{};
            m.name             = "Creature Skin";
            m.shadingModel     = ShadingModel::Subsurface;
            m.baseColor        = { 1, 1, 1 };
            m.roughness        = 1.0f;
            // Diffuse mean free paths of skin (3.7, 1.4, 0.7 mm) over 3.5 = Burley's d (Christensen and Burley 2015); the pass scales by 35 mm.
            m.subsurfaceColor  = { 1.0f, 0.373f, 0.186f };
            m.subsurfaceRadius = 0.030f;
            m.layerWeight      = 0.0f;
            m.baseColorTexture.id = texture("Color", TextureKind::Color, [](const SkinTexel& t, u8* o) { o[0] = t.color[0]; o[1] = t.color[1]; o[2] = t.color[2]; o[3] = 255; });
            m.normalTexture.id    = texture("Normal", TextureKind::Normal, [](const SkinTexel& t, u8* o) {
                const f32 x = static_cast<f32>(t.nx) / 127.5f - 1.0f, y = static_cast<f32>(t.ny) / 127.5f - 1.0f;
                o[0] = t.nx; o[1] = t.ny; o[2] = unorm8(std::sqrt((std::max)(1.0f - x * x - y * y, 0.0f)) * 0.5f + 0.5f); o[3] = 255;
            });
            m.metallicRoughnessTexture.id = texture("Roughness", TextureKind::Linear, [](const SkinTexel& t, u8* o) { o[0] = 0; o[1] = t.roughness; o[2] = 0; o[3] = 255; });
            m.thicknessTexture.id         = texture("Thickness Cavity", TextureKind::Linear, [](const SkinTexel& t, u8* o) { o[0] = t.thickness; o[1] = t.cavity; o[2] = 0; o[3] = 255; });
            m.detailNormalTexture.id = assets.addTextureSource("generated://creature/skin/Micro", "Creature Skin Micro", TextureKind::Normal, kVersion, [](std::vector<u8>& rgba, u32& w, u32& h) {
                constexpr u32 kSize = 512;
                w = h = kSize;
                rgba.resize(static_cast<usize>(kSize) * kSize * 4);
                parallelFor(kSize, [&](u32 y) {
                    for (u32 x = 0; x < kSize; ++x)
                    {
                        const auto at = [&](f32 dx, f32 dy) { return microHeight((static_cast<f32>(x) + 0.5f + dx) / kSize, (static_cast<f32>(y) + 0.5f + dy) / kSize); };
                        const Vec3 n = Vec3{ (at(-1, 0) - at(1, 0)) * 1.6f, (at(0, -1) - at(0, 1)) * 1.6f, 1.0f }.normalized();
                        u8* o = &rgba[(static_cast<usize>(y) * kSize + x) * 4];
                        o[0] = unorm8(n.x * 0.5f + 0.5f); o[1] = unorm8(n.y * 0.5f + 0.5f); o[2] = unorm8(n.z * 0.5f + 0.5f); o[3] = 255;
                    }
                });
                return true;
            });
            m.detailNormalScale    = 45.0f;
            m.detailNormalStrength = 0.55f;
            m.secondLobe           = 0.22f;
            m.secondLobeRoughness  = 0.62f;
            m.cavityStrength       = 0.85f;
            return assets.addMaterial(kCreatureSkin, std::move(m));
        }

        u64 makeEyeMaterial(AssetDatabase& assets)
        {
            MaterialAsset m{};
            m.name             = "Creature Eye";
            m.shadingModel     = ShadingModel::Eye;
            m.baseColor        = { 1, 1, 1 };
            m.roughness        = 0.14f;
            m.corneaRoughness  = 0.04f;
            m.irisAngle        = 25.0f;
            m.irisDepth        = 0.12f;
            m.limbalDarkening  = 0.75f;
            m.cavityStrength   = 1.0f;
            m.subsurfaceColor  = { 1.0f, 0.45f, 0.30f };
            m.subsurfaceRadius = 0.03f;
            m.layerWeight      = 0.0f;
            // G: how much of the space above the eyeball the lids and the socket leave open (right eye, at rest).
            m.thicknessTexture.id = assets.addTextureSource("generated://creature/eye/Occlusion", "Creature Eye Occlusion", TextureKind::Linear, kVersion, [](std::vector<u8>& rgba, u32& w, u32& h) {
                constexpr u32 kSize = 256;
                w = h = kSize;
                rgba.resize(static_cast<usize>(kSize) * kSize * 4);
                const Field& field = Field::get();
                parallelFor(kSize, [&](u32 y) {
                    for (u32 x = 0; x < kSize; ++x)
                    {
                        const f32 dx = (static_cast<f32>(x) + 0.5f) / kSize - 0.5f, dy = (static_cast<f32>(y) + 0.5f) / kSize - 0.5f;
                        const f32 r = std::sqrt(dx * dx + dy * dy), polar = (std::min)(r * 2.0f, 1.0f) * kPi;
                        const Vec3 d = r > 1e-6f ? Vec3{ std::sin(polar) * dx / r, std::sin(polar) * dy / r, std::cos(polar) } : Vec3{ 0, 0, 1 };
                        f32 open = 1.0f;
                        for (const f32 reach : { 0.0025f, 0.006f, 0.014f, 0.028f }) open -= sat((reach - field(kEye + d * (kEyeRadius + reach))) / reach) * 0.32f;
                        u8* o = &rgba[(static_cast<usize>(y) * kSize + x) * 4];
                        o[0] = 255; o[1] = unorm8(open); o[2] = 0; o[3] = 255;
                    }
                });
                return true;
            });
            m.baseColorTexture.id = assets.addTextureSource("generated://creature/eye/Color", "Creature Eye Color", TextureKind::Color, kVersion, [](std::vector<u8>& rgba, u32& w, u32& h) {
                constexpr u32 kSize = 1024;
                w = h = kSize;
                rgba.resize(static_cast<usize>(kSize) * kSize * 4);
                for (u32 y = 0; y < kSize; ++y)
                    for (u32 x = 0; x < kSize; ++x)
                    {
                        const f32 dx = (static_cast<f32>(x) + 0.5f) / kSize - 0.5f, dy = (static_cast<f32>(y) + 0.5f) / kSize - 0.5f;
                        const f32 deg = std::sqrt(dx * dx + dy * dy) * 360.0f, turn = std::atan2(dy, dx);  // angle from the front
                        const Vec3 ring{ std::cos(turn), std::sin(turn), 0 };
                        const f32 vein = fbm3(ring * 5.0f + Vec3{ 0, 0, deg * 0.05f }, 91, 4);
                        Vec3 c = mix(Vec3{ 0.50f, 0.40f, 0.33f }, Vec3{ 0.27f, 0.15f, 0.10f }, smooth(26.0f, 58.0f, deg));  // the white: brownish, darker outwards
                        c = mix(c, Vec3{ 0.38f, 0.10f, 0.07f }, smooth(0.62f, 0.80f, vein) * smooth(28.0f, 50.0f, deg) * 0.7f);
                        const f32 fibre = 0.55f * noise3(ring * 26.0f + Vec3{ 0, 0, deg * 0.08f }, 92) + 0.45f * noise3(ring * 60.0f + Vec3{ 0, 0, deg * 0.16f }, 93);
                        Vec3 iris = mix(Vec3{ 0.110f, 0.034f, 0.006f }, Vec3{ 0.560f, 0.270f, 0.038f }, smooth(0.25f, 0.72f, fibre));   // golden
                        iris = mix(iris, Vec3{ 0.420f, 0.150f, 0.020f }, smooth(14.5f, 10.5f, deg) * 0.60f);
                        iris = iris * (1.0f - 0.80f * smooth(20.0f, 25.0f, deg));                            // dark rim
                        c = mix(iris, c, smooth(24.0f, 26.5f, deg));
                        c = mix(Vec3{ 0.004f, 0.003f, 0.003f }, c, smooth(8.2f, 9.6f, deg + (fibre - 0.5f) * 0.8f));  // pupil
                        u8* o = &rgba[(static_cast<usize>(y) * kSize + x) * 4];
                        o[0] = srgb8(c.x); o[1] = srgb8(c.y); o[2] = srgb8(c.z); o[3] = 255;
                    }
                return true;
            });
            return assets.addMaterial(kCreatureEye, std::move(m));
        }

        // ---- clips -------------------------------------------------------------------------
        Quat turn(const Vec3& axis, f32 degrees) { return Quat::fromAxisAngle(axis.normalized(), degrees * kPi / 180.0f); }

        // `pose` fills rotations (relative to rest) and the offset of the hips for a phase 0 .. 1.
        AnimClipAsset makeClip(const char* name, f32 seconds, u32 keys, const std::function<void(f32, std::array<Quat, BoneCount>&, Vec3&)>& pose)
        {
            AnimClipAsset clip{};
            clip.name = name; clip.duration = seconds; clip.looping = true;
            clip.tracks.resize(BoneCount);
            for (i32 b = 0; b < BoneCount; ++b) { clip.tracks[static_cast<usize>(b)].boneIndex = b; clip.tracks[static_cast<usize>(b)].boneName = boneDefs()[static_cast<usize>(b)].name; }
            for (u32 k = 0; k <= keys; ++k)
            {
                const f32 phase = static_cast<f32>(k) / static_cast<f32>(keys), t = phase * seconds;
                std::array<Quat, BoneCount> q;
                q.fill(Quat::identity());
                Vec3 hips{};
                pose(k == keys ? 0.0f : phase, q, hips);
                for (usize b = 0; b < BoneCount; ++b) clip.tracks[b].rotations.push_back({ t, q[b].normalized() });
                clip.tracks[Hips].positions.push_back({ t, boneDefs()[Hips].at + hips });
            }
            return clip;
        }

        // What both clips share: hanging arms, half closed hands, the tail.
        void basePose(f32 phase, std::array<Quat, BoneCount>& q, f32 hang, f32 grip, f32 sway)
        {
            const HandFrame h = handFrame();
            for (i32 side = 0; side < 2; ++side)
            {
                const i32 o = side * kSide;
                const f32 s = side ? -1.0f : 1.0f;
                const auto mirrored = [&](Vec3 a) { if (side) { a.y = -a.y; a.z = -a.z; } return a; };  // axis of the mirrored rotation
                q[static_cast<usize>(ClavR + o)]    = turn({ 0, 0, 1 }, -4.0f * s);
                q[static_cast<usize>(UpperArmR + o)] = turn({ 0, 0, 1 }, -hang * s);
                q[static_cast<usize>(ForearmR + o)] = turn(mirrored(Vec3::cross(kWrist - kElbow, Vec3{ 0, 0, 1 })), 16.0f);
                for (i32 f = 0; f < 4; ++f)
                    for (i32 i = 0; i < 3; ++i)
                        q[static_cast<usize>(IndexR1 + f * 3 + i + o)] = turn(mirrored(Vec3::cross(h.u, h.n)), grip * (0.8f + 0.25f * static_cast<f32>(i) + 0.10f * static_cast<f32>(f)));
            }
            for (i32 i = 0; i < 8; ++i)
            {
                const f32 a = phase * kTwoPi - static_cast<f32>(i) * 0.55f;
                q[static_cast<usize>(Tail1 + i)] = turn({ 0, 1, 0 }, std::sin(a) * sway * (0.5f + 0.13f * static_cast<f32>(i))) * turn({ 1, 0, 0 }, std::sin(a + 1.3f) * sway * 0.35f);
            }
        }

        AnimClipAsset idleClip()
        {
            AnimClipAsset clip = makeClip("Creature Idle", 6.0f, 48, [](f32 ph, std::array<Quat, BoneCount>& q, Vec3& hips) {
                const f32 a = ph * kTwoPi, breath = std::sin(a * 2.0f);
                basePose(ph, q, 30.0f + breath * 0.8f, 17.0f, 7.0f);
                hips = { std::sin(a) * 0.006f, breath * 0.0015f - 0.004f, 0 };
                q[Spine1] = turn({ 1, 0, 0 }, 4.0f) * turn({ 0, 0, 1 }, std::sin(a) * 0.8f);
                q[Spine2] = turn({ 1, 0, 0 }, 4.0f - breath * 0.7f);
                q[Chest]  = turn({ 1, 0, 0 }, 4.0f - breath * 1.1f);
                q[Neck]   = turn({ 1, 0, 0 }, 5.0f);
                q[Head]   = turn({ 0, 1, 0 }, std::sin(a) * 9.0f + std::sin(a * 3.0f) * 1.5f) * turn({ 1, 0, 0 }, -14.0f + std::sin(a * 2.0f + 0.7f) * 1.5f);
                q[Jaw]    = turn({ 1, 0, 0 }, 0.6f + 0.5f * breath);
            });
            // T13.6: it blinks.
            for (const char* name : { "Blink L", "Blink R" })
            {
                MorphTrack t{ name, morphHash(name), {} };
                for (const f32 at : { 1.30f, 4.10f, 4.42f })
                    for (const auto& [d, w] : { std::pair{ -0.09f, 0.0f }, { 0.0f, 1.0f }, { 0.05f, 1.0f }, { 0.18f, 0.0f } }) t.keys.push_back({ at + d, w });
                clip.morphs.push_back(std::move(t));
            }
            return clip;
        }

        AnimClipAsset walkClip()
        {
            return makeClip("Creature Walk", 1.15f, 32, [](f32 ph, std::array<Quat, BoneCount>& q, Vec3& hips) {
                const f32 a = ph * kTwoPi;
                basePose(ph, q, 31.0f, 24.0f, 9.0f);
                hips = { std::sin(a) * 0.014f, -0.022f + 0.014f * std::cos(a * 2.0f), 0 };
                q[Hips]   = turn({ 0, 1, 0 }, std::sin(a) * -6.0f) * turn({ 0, 0, 1 }, std::sin(a) * -2.5f);
                q[Spine1] = turn({ 1, 0, 0 }, 7.0f) * turn({ 0, 1, 0 }, std::sin(a) * 4.0f);
                q[Spine2] = turn({ 1, 0, 0 }, 5.0f) * turn({ 0, 1, 0 }, std::sin(a) * 4.0f);
                q[Chest]  = turn({ 1, 0, 0 }, 4.0f) * turn({ 0, 1, 0 }, std::sin(a) * 4.0f);
                q[Neck]   = turn({ 1, 0, 0 }, 4.0f) * turn({ 0, 1, 0 }, std::sin(a) * -3.0f);
                q[Head]   = turn({ 1, 0, 0 }, -18.0f + std::sin(a * 2.0f)) * turn({ 0, 1, 0 }, std::sin(a) * -3.0f);
                for (i32 side = 0; side < 2; ++side)
                {
                    const i32 o = side * kSide;
                    const f32 b = a + (side ? kPi : 0.0f), swing = std::sin(b);           // > 0: this leg is in front
                    const f32 lift = (std::max)(0.0f, std::cos(b));                        // while it moves forwards
                    q[static_cast<usize>(ThighR + o)] = turn({ 1, 0, 0 }, -swing * 25.0f - lift * 12.0f - 3.0f);
                    q[static_cast<usize>(ShinR + o)]  = turn({ 1, 0, 0 }, 7.0f + lift * 46.0f + (std::max)(0.0f, -swing) * 8.0f);
                    q[static_cast<usize>(FootR + o)]  = turn({ 1, 0, 0 }, swing * 13.0f - lift * 20.0f - 4.0f);
                    q[static_cast<usize>(ToesR + o)]  = turn({ 1, 0, 0 }, -(std::max)(0.0f, -swing) * 22.0f);
                    const auto arm = static_cast<usize>(UpperArmR + o), fore = static_cast<usize>(ForearmR + o);
                    q[arm]  = turn({ 1, 0, 0 }, swing * 24.0f) * q[arm];
                    q[fore] = turn({ 1, 0, 0 }, -6.0f + (std::min)(0.0f, swing) * 14.0f) * q[fore];
                }
            });
        }
    }

    MeshData makeCreatureBody(f32 detail)
    {
        if (detail == 1.0f) return creatureBody().mesh;
        const Surface s = meshField(Field::get(), detail);
        return unwrap(s, skinSurface(Field::get(), s)).mesh;
    }

    MeshData makeCreatureEyes()
    {
        MeshData m;
        constexpr u32 kRings = 40, kSegments = 56;
        for (u32 eye = 0; eye < 2; ++eye)
        {
            const Vec3 c{ eye ? -kEye.x : kEye.x, kEye.y, kEye.z };
            const u32 base = static_cast<u32>(m.vertices.size());
            const f32 mirror = eye ? -1.0f : 1.0f;  // the left eye mirrors the texture (the occlusion of the lids is in it)
            for (u32 r = 0; r <= kRings; ++r)
                for (u32 s = 0; s <= kSegments; ++s)
                {
                    // rings around the view axis, denser at the front
                    const f32 t = static_cast<f32>(r) / kRings, polar = kPi * std::pow(t, 1.35f), around = kTwoPi * static_cast<f32>(s) / kSegments;
                    const auto radius = [](f32 a) { return kEyeRadius - 0.0001f + 0.0009f * smooth(0.52f, 0.20f, a); };  // the cornea bulges
                    const auto at = [&](f32 p) { return Vec3{ std::sin(p) * std::cos(around), std::sin(p) * std::sin(around), std::cos(p) } * radius(p); };
                    const Vec3 dir = at(polar);
                    Vertex v{};
                    v.position = c + dir;
                    v.normal   = dir.normalized();  // the shape of the cornea comes from Eye.hlsli, which needs these axes:
                    v.tangent  = Vec4(Vec3{ std::cos(polar) * std::cos(around), std::cos(polar) * std::sin(around), -std::sin(polar) }, mirror);
                    v.uv       = { 0.5f + 0.5f * polar / kPi * std::cos(around) * mirror, 0.5f + 0.5f * polar / kPi * std::sin(around) };
                    m.vertices.push_back(v);
                    SkinWeight w{};
                    w.joints[0] = eye ? EyeL : EyeR;
                    m.skinWeights.push_back(w);
                }
            for (u32 r = 0; r < kRings; ++r)
                for (u32 s = 0; s < kSegments; ++s)
                {
                    const u32 a = base + r * (kSegments + 1) + s, b = a + kSegments + 1;
                    for (const std::array<u32, 3>& t : { std::array<u32, 3>{ a, b, b + 1 }, std::array<u32, 3>{ a, b + 1, a + 1 } })
                    {
                        const Vec3 g = Vec3::cross(m.vertices[t[1]].position - m.vertices[t[0]].position, m.vertices[t[2]].position - m.vertices[t[0]].position);
                        if (g.lengthSq() < 1e-18f) continue;
                        const bool flip = Vec3::dot(g, m.vertices[t[0]].position - c) < 0.0f;
                        m.indices.insert(m.indices.end(), { t[0], flip ? t[2] : t[1], flip ? t[1] : t[2] });
                    }
                }
        }
        return m;
    }

    // T13.6: what an open mouth shows. At rest all of it is inside the lips and the jaw.
    MeshData makeCreatureMouth(bool tongue)
    {
        MeshData m;
        // A rounded box (superellipsoid): `f` forwards, up is y.
        const auto blob = [&](const Vec3& c, const Vec3& r, const Vec3& f, f32 square, f32 taper, bool jaw) {
            constexpr u32 kRings = 10, kSegments = 14;
            const Vec3 up{ 0, 1, 0 }, side = Vec3::cross(up, f);
            const u32 base = static_cast<u32>(m.vertices.size());
            const auto power = [&](f32 v) { return std::copysign(std::pow(std::fabs(v), square), v); };
            for (u32 i = 0; i <= kRings; ++i)
                for (u32 k = 0; k <= kSegments; ++k)
                {
                    const f32 a = kPi * (static_cast<f32>(i) / kRings - 0.5f), b = kTwoPi * static_cast<f32>(k) / kSegments;
                    const f32 y = power(std::sin(a)), narrow = mix(1.0f, taper, 0.5f - 0.5f * y);
                    const Vec3 l{ power(std::cos(a)) * power(std::cos(b)) * narrow, y, power(std::cos(a)) * power(std::sin(b)) * narrow };
                    Vertex v{};
                    v.position = c + side * (l.x * r.x) + up * (l.y * r.y) + f * (l.z * r.z);
                    v.normal   = (side * (std::cos(a) * std::cos(b) / r.x) + up * (std::sin(a) / r.y) + f * (std::cos(a) * std::sin(b) / r.z)).normalized();
                    v.tangent  = Vec4(std::fabs(v.normal.y) > 0.99f ? side : Vec3::cross(up, v.normal).normalized(), 1.0f);
                    v.uv       = { static_cast<f32>(k) / kSegments, static_cast<f32>(i) / kRings };
                    m.vertices.push_back(v);
                    SkinWeight w{};
                    w.joints[0] = jaw ? Jaw : Head;
                    m.skinWeights.push_back(w);
                }
            for (u32 i = 0; i < kRings; ++i)
                for (u32 k = 0; k < kSegments; ++k)
                {
                    const u32 p = base + i * (kSegments + 1) + k, q = p + kSegments + 1;
                    for (const std::array<u32, 3>& t : { std::array<u32, 3>{ p, q, q + 1 }, std::array<u32, 3>{ p, q + 1, p + 1 } })
                    {
                        const Vec3 g = Vec3::cross(m.vertices[t[1]].position - m.vertices[t[0]].position, m.vertices[t[2]].position - m.vertices[t[0]].position);
                        if (g.lengthSq() < 1e-20f) continue;
                        const bool flip = Vec3::dot(g, m.vertices[t[0]].position - c) < 0.0f;
                        m.indices.insert(m.indices.end(), { t[0], flip ? t[2] : t[1], flip ? t[1] : t[2] });
                    }
                }
        };
        MorphTarget jaw{ "Jaw Open", {} };
        const auto hinge = [&](u32 from) {  // the lower half turns with the jaw of the body
            for (u32 v = from; v < m.vertices.size(); ++v)
            {
                constexpr f32 a = 13.0f * kPi / 180.0f;
                const f32 y = m.vertices[v].position.y - kHead.y + 0.0280f, z = m.vertices[v].position.z - kHead.z - 0.0020f, s = std::sin(a), c = std::cos(a);
                const Vec3 n = m.vertices[v].normal;
                jaw.deltas.push_back({ v, { 0.0f, y * c - z * s - y, y * s + z * c - z }, { 0.0f, n.y * c - n.z * s - n.y, n.y * s + n.z * c - n.z } });
            }
        };
        if (tongue)
        {
            blob(kHead + Vec3{ 0, -0.0705f, 0.0640f }, { 0.0175f, 0.0062f, 0.0270f }, { 0, 0, 1 }, 1.0f, 1.0f, true);
            hinge(0);
        }
        else
            for (const bool lower : { false, true })
            {
                const u32 from = static_cast<u32>(m.vertices.size());
                // An arc of six on each side, half widths from the middle outwards: two incisors, the canine, three that chew.
                const f32 widths[6] = { lower ? 0.0021f : 0.0030f, lower ? 0.0022f : 0.0024f, 0.0026f, 0.0029f, 0.0034f, 0.0036f };
                f32 along = 0.0f;
                for (u32 i = 0; i < 6; ++i)
                {
                    along += widths[i];
                    // The arc: half an ellipse, walked by length (its curvature is small enough for one step per tooth).
                    const f32 rx = lower ? 0.0235f : 0.0250f, rz = lower ? 0.0330f : 0.0350f, angle = along / mix(rx, rz, 0.55f * static_cast<f32>(i) / 5.0f);
                    const Vec3 at{ rx * std::sin(angle), 0.0f, (lower ? 0.0615f : 0.0625f) + rz * std::cos(angle) };
                    const Vec3 f = Vec3{ std::sin(angle) / rx, 0.0f, std::cos(angle) / rz }.normalized();
                    const bool canine = i == 2;
                    const f32 half = (canine ? 0.0082f : 0.0066f) - 0.0004f * static_cast<f32>(i > 2 ? i - 2 : 0), edge = lower ? (canine ? -0.0592f : -0.0600f) : (canine ? -0.0690f : -0.0655f);
                    for (const f32 sx : { 1.0f, -1.0f })
                        blob(kHead + Vec3{ at.x * sx, lower ? edge - half : edge + half, at.z }, { widths[i] * (canine && lower ? 0.50f : 0.98f), half, canine ? 0.0028f : i > 2 ? 0.0034f : 0.0019f }, { f.x * sx, 0.0f, f.z }, canine ? 0.85f : 0.55f, lower ? (canine ? 2.3f : 1.05f) : (canine ? 0.35f : 0.92f), lower);
                    along += widths[i];
                }
                if (lower) hinge(from);
            }
        m.morphs.push_back(std::move(jaw));
        return m;
    }

    MeshData makeCreatureCape(std::vector<f32>* freedom)
    {
        constexpr u32 kColumns = 36, kRows = 48;
        constexpr f32 kLength = 1.16f, kHalf = 112.0f * kDegToRad, kRoom = 0.034f, kTop = 1.395f;
        const MeshData& body = creatureBody().mesh;
        const Vec3 axis{ 0.0f, 0.0f, -0.012f };

        // What it lies on: trunk and shoulders. Around the neck, by direction: how far the body reaches at each height.
        struct Place { f32 angle, r; u32 vertex; };
        std::vector<Place> trunk;
        for (u32 v = 0; v < body.vertices.size(); ++v)
        {
            const Vec3& p = body.vertices[v].position;
            if (p.y < 0.80f || p.y > kTop) continue;
            f32 w = 0.0f;
            for (u32 k = 0; k < 4; ++k)
            {
                const i32 j = static_cast<i32>(body.skinWeights[v].joints[k]);
                if (j <= Neck || j == ClavR || j == ClavL || ((j == UpperArmR || j == UpperArmL) && p.y > 1.26f)) w += body.skinWeights[v].weights[k];
            }
            if (w < 0.6f) continue;
            const f32 x = p.x - axis.x, z = p.z - axis.z;
            trunk.push_back({ std::atan2(x, -z), std::sqrt(x * x + z * z), v });
        }
        // A tight cloth over them is the hull from the neck to the widest point; from there it falls.
        std::vector<std::array<Vec2, kRows + 1>> profile(kColumns + 1);  // radius, height
        for (u32 c = 0; c <= kColumns; ++c)
        {
            const f32 angle = kHalf * (1.0f - 2.0f * static_cast<f32>(c) / kColumns);
            std::vector<Vec2> pts;
            f32 collar = 0.0f;
            for (const Place& t : trunk)
                if (std::abs(t.angle - angle) < 9.0f * kDegToRad)
                {
                    const Vec3& p = body.vertices[t.vertex].position;
                    pts.push_back({ t.r + kRoom, p.y + kRoom });
                    if (p.y > kTop - 0.02f) collar = (std::max)(collar, t.r + kRoom);
                }
            std::vector<Vec2> hull{ { (std::max)(collar, 0.075f), kTop + 0.6f * kRoom } };
            for (;;)
            {
                const Vec2 at = hull.back();
                f32 best = -1e9f;
                Vec2 next{};
                for (const Vec2& p : pts)
                    if (p.x > at.x + 1e-4f)
                        if (const f32 slope = (p.y - at.y) / (p.x - at.x); slope > best) { best = slope; next = p; }
                if (best < -1e8f) break;
                hull.push_back(next);
            }
            hull.push_back({ hull.back().x + 0.02f, hull.back().y - 2.0f });
            usize piece = 0;
            f32 before = 0.0f;
            for (u32 r = 0; r <= kRows; ++r)
            {
                const f32 s = kLength * static_cast<f32>(r) / kRows;
                f32 len = Vec2{ hull[piece + 1].x - hull[piece].x, hull[piece + 1].y - hull[piece].y }.length();
                while (s > before + len && piece + 2 < hull.size())
                {
                    before += len;
                    ++piece;
                    len = Vec2{ hull[piece + 1].x - hull[piece].x, hull[piece + 1].y - hull[piece].y }.length();
                }
                const f32 t = (s - before) / (std::max)(len, 1e-6f);
                profile[c][r] = { std::lerp(hull[piece].x, hull[piece + 1].x, t), std::lerp(hull[piece].y, hull[piece + 1].y, t) };
            }
        }
        for (u32 pass = 0; pass < 6; ++pass)  // even out the steps between directions
        {
            const auto old = profile;
            for (u32 c = 0; c <= kColumns; ++c)
                for (u32 r = 0; r <= kRows; ++r)
                {
                    const Vec2 &a = old[c > 0 ? c - 1 : c][r], &b = old[c][r], &d = old[c < kColumns ? c + 1 : c][r];
                    profile[c][r] = { (a.x + 2.0f * b.x + d.x) * 0.25f, (a.y + 2.0f * b.y + d.y) * 0.25f };
                }
        }

        MeshData m = makeClothSheet(1.0f, 1.0f, kColumns, kRows);
        const u32 across = kColumns + 1, side = across * (kRows + 1);
        m.skinWeights.resize(m.vertices.size());
        if (freedom) freedom->assign(m.vertices.size(), 0.0f);
        const auto place = [&](u32 c, u32 r) {
            const f32 s = kLength * static_cast<f32>(r) / kRows, fall = smooth(0.20f, 1.0f, s);
            const f32 angle = kHalf * (1.0f - 2.0f * static_cast<f32>(c) / kColumns) * (1.0f + 0.12f * fall);
            const f32 radius = profile[c][r].x + 0.10f * fall + 0.016f * fall * std::sin(angle * 13.0f);  // wider below, so that it folds
            return axis + Vec3{ std::sin(angle) * radius, profile[c][r].y, -std::cos(angle) * radius };
        };
        for (u32 r = 0; r <= kRows; ++r)
            for (u32 c = 0; c <= kColumns; ++c)
            {
                const u32 i = r * across + c;
                const Vec3 p = place(c, r);
                const Vec3 u = place((std::min)(c + 1, kColumns), r) - place(c > 0 ? c - 1 : 0, r), v = place(c, (std::min)(r + 1, kRows)) - place(c, r > 0 ? r - 1 : 0);
                const Vec3 n = Vec3::cross(v, u).normalized(), t = u.normalized();
                const f32 s = kLength * static_cast<f32>(r) / kRows;
                // The collar moves with what is under it; further down the chest carries it.
                f32 sum[BoneCount]{};
                std::array<std::pair<f32, u32>, 12> close;
                close.fill({ 1e9f, 0u });
                for (const Place& q : trunk)
                    if (const f32 d = (body.vertices[q.vertex].position - p).lengthSq(); d < close.back().first)
                    {
                        close.back() = { d, q.vertex };
                        for (usize k = close.size() - 1; k > 0 && close[k].first < close[k - 1].first; --k) std::swap(close[k], close[k - 1]);
                    }
                for (const auto& [d, q] : close)
                    for (u32 k = 0; k < 4; ++k) sum[body.skinWeights[q].joints[k]] += body.skinWeights[q].weights[k] / (d + 1e-4f);
                f32 total = 0.0f;
                for (const f32 w : sum) total += w;
                const f32 chest = smooth(0.10f, 0.32f, s);
                for (f32& w : sum) w *= (1.0f - chest) / total;
                sum[Chest] += chest;
                SkinWeight w{};
                w.weights[0] = 0.0f;
                f32 kept = 0.0f;
                for (u32 k = 0; k < 4; ++k)
                {
                    const u32 j = static_cast<u32>(std::max_element(sum, sum + BoneCount) - sum);
                    w.joints[k]  = j;
                    w.weights[k] = sum[j];
                    kept += sum[j];
                    sum[j] = 0.0f;
                }
                for (f32& k : w.weights) k /= kept;
                for (const u32 at : { i, i + side })
                {
                    m.vertices[at].position = p;
                    m.vertices[at].normal   = at == i ? n : -n;
                    m.vertices[at].tangent  = Vec4(t, at == i ? 1.0f : -1.0f);
                    m.vertices[at].uv       = { static_cast<f32>(c) / kColumns, s / kLength };
                    m.skinWeights[at]       = w;
                    if (freedom) (*freedom)[at] = r < 2 ? 0.0f : 0.02f + 0.98f * smooth(0.04f, 0.30f, s);
                }
            }
        // A slit from the waist down lets the tail out. Its left lip gets points of its own, a few millimetres aside.
        constexpr u32 kMiddle = kColumns / 2, kWaist = kRows * 38 / 100;
        const usize quads = static_cast<usize>(kColumns) * kRows * 6;
        const u32 lip = static_cast<u32>(m.vertices.size());
        for (u32 back = 0; back < 2; ++back)
            for (u32 r = kWaist + 1; r <= kRows; ++r)
            {
                const u32 from = back * side + r * across + kMiddle;
                Vertex v   = m.vertices[from];
                v.position += (m.vertices[from + 1].position - v.position).normalized() * 0.004f;
                m.vertices.push_back(v);
                m.skinWeights.push_back(SkinWeight{ m.skinWeights[from] });
                if (freedom) freedom->push_back((*freedom)[from]);
            }
        const auto left = [&](u32 back, u32 r) { return r > kWaist ? lip + back * (kRows - kWaist) + r - kWaist - 1 : back * side + r * across + kMiddle; };
        for (usize i = 0; i < 2 * quads; ++i)
        {
            const u32 back = i < quads ? 0u : 1u;
            const usize cell = (i - back * quads) / 6;
            if (cell % kColumns < kMiddle) continue;
            const u32 at = m.indices[i] - back * side, r = at / across;
            if (at % across == kMiddle && r > kWaist) m.indices[i] = left(back, r);
        }
        for (u32 r = kWaist; r < kRows; ++r)  // and an edge along both lips
        {
            const u32 a = r * across + kMiddle, b = a + across, c = left(0, r + 1), d = left(0, r), c2 = left(1, r + 1), d2 = left(1, r);
            for (const u32 k : { a, b, a + side, b, b + side, a + side, c, d, c2, d, d2, c2 }) m.indices.push_back(k);
        }
        return m;
    }

    std::string checkCreatureCape()
    {
        std::vector<f32> freedom;
        const MeshData m = makeCreatureCape(&freedom);
        const ClothCage c = makeCloth(m.vertices, m.indices, freedom);
        if (!c.problem.empty()) return c.problem;
        if (c.particles.size() != 37 * 49 + 30 || !c.twoSided) return "front and back are not one sheet";
        const Field& f = Field::get();
        for (usize i = 0; i < m.vertices.size(); ++i)
        {
            const Vertex& v = m.vertices[i];
            const f32 sum = m.skinWeights[i].weights[0] + m.skinWeights[i].weights[1] + m.skinWeights[i].weights[2] + m.skinWeights[i].weights[3];
            if (std::abs(sum - 1.0f) > 1e-3f || std::abs(v.normal.length() - 1.0f) > 1e-3f) return "weights or normals without length one";
            if (v.position.y > 1.2f && std::abs(v.position.x) < 0.20f && f(v.position) < 0.004f)  // the arms push it out by themselves
                return std::format("it sinks into the body at {:.2f} {:.2f} {:.2f}", v.position.x, v.position.y, v.position.z);
        }
        return {};
    }

    SkeletonAsset makeCreatureSkeleton()
    {
        SkeletonAsset s{};
        s.name = "Creature Skeleton";
        for (const BoneDef& d : boneDefs())
        {
            BoneInfo b{};
            b.name              = d.name;
            b.parentIndex       = d.parent;
            b.restPosition      = d.parent < 0 ? d.at : d.at - boneDefs()[static_cast<usize>(d.parent)].at;
            b.inverseBindMatrix = Mat4::translation(-d.at);
            s.bones.push_back(std::move(b));
        }
        return s;
    }

    bool loadBuiltinCreature(AssetDatabase& assets, u64 id)
    {
        if (id == 0) return false;
        const auto is = [&](const char* path) { return id == AssetDatabase::idFromPath(path); };
        if (is(kCreatureMesh)) { if (!assets.mesh(id)) (void)assets.addMesh(kCreatureMesh, "Creature", creatureBody().mesh, false); return true; }
        if (is(kCreatureEyesMesh)) { if (!assets.mesh(id)) (void)assets.addMesh(kCreatureEyesMesh, "Creature Eyes", makeCreatureEyes()); return true; }
        for (const bool tongue : { false, true })
        {
            if (is(tongue ? kCreatureTongue : kCreatureTeeth)) { if (!assets.mesh(id)) (void)assets.addMesh(tongue ? kCreatureTongue : kCreatureTeeth, tongue ? "Creature Tongue" : "Creature Teeth", makeCreatureMouth(tongue)); return true; }
            if (!is(tongue ? kCreatureTongueSkin : kCreatureEnamel)) continue;
            if (assets.material(id)) return true;
            MaterialAsset m{};
            m.name             = tongue ? "Creature Tongue" : "Creature Enamel";
            m.shadingModel     = ShadingModel::Subsurface;
            m.baseColor        = tongue ? Vec3{ 0.36f, 0.095f, 0.085f } : Vec3{ 0.62f, 0.54f, 0.40f };
            m.roughness        = tongue ? 0.38f : 0.22f;
            m.subsurfaceColor  = tongue ? Vec3{ 1.0f, 0.373f, 0.186f } : Vec3{ 1.0f, 0.85f, 0.65f };
            m.subsurfaceRadius = tongue ? 0.030f : 0.012f;
            (void)assets.addMaterial(tongue ? kCreatureTongueSkin : kCreatureEnamel, std::move(m));
            return true;
        }
        if (is(kCreatureCape)) { if (!assets.mesh(id)) (void)assets.addMesh(kCreatureCape, "Creature Cape", makeCreatureCape(), false); return true; }
        if (is(kClothMaterial)) { if (!assets.material(id)) (void)makeClothMaterial(assets, kClothMaterial, "Cloth Red", { 0.36f, 0.024f, 0.018f }, { 0.36f, 0.08f, 0.06f }); return true; }
        if (is(kLinenMaterial)) { if (!assets.material(id)) (void)makeClothMaterial(assets, kLinenMaterial, "Cloth Linen", { 0.72f, 0.60f, 0.44f }, { 0.26f, 0.24f, 0.20f }); return true; }
        if (is(kClothSheetMesh)) { if (!assets.mesh(id)) (void)assets.addMesh(kClothSheetMesh, "Cloth Sheet", makeClothSheet(1.2f, 1.8f, 32, 48), false); return true; }
        if (is(kCreatureSkin)) { if (!assets.material(id)) (void)makeSkinMaterial(assets); return true; }
        if (is(kCreatureEye)) { if (!assets.material(id)) (void)makeEyeMaterial(assets); return true; }
        if (is(kCreatureSkeleton)) { if (!assets.skeleton(id)) (void)assets.addSkeleton(kCreatureSkeleton, makeCreatureSkeleton()); return true; }
        if (is(kCreatureIdle)) { if (!assets.animClip(id)) (void)assets.addAnimClip(kCreatureIdle, idleClip()); return true; }
        if (is(kCreatureWalk)) { if (!assets.animClip(id)) (void)assets.addAnimClip(kCreatureWalk, walkClip()); return true; }
        return loadFighterAsset(assets, id) || loadHeroClip(assets, id);  // T21.6 / T22.4
    }

    void loadReferencedCreature(Scene& scene, AssetDatabase& assets)
    {
        auto& reg = scene.registry();
        reg.each<SkinnedMeshComponent>([&](ecs::EntityId, SkinnedMeshComponent& s) {
            if (s.skeleton.id != 0 && !assets.skeleton(s.skeleton.id)) (void)loadBuiltinCreature(assets, s.skeleton.id);
            if (s.clip.id != 0 && !assets.animClip(s.clip.id)) (void)loadBuiltinCreature(assets, s.clip.id);
        });
        std::array<u64, 256> meshes{}, materials{};  // T15.1: seen a moment ago
        reg.each<MeshRendererComponent>([&](ecs::EntityId, MeshRendererComponent& m) {
            if (meshes[m.mesh.id & 255u] == m.mesh.id && materials[m.material.id & 255u] == m.material.id) return;
            meshes[m.mesh.id & 255u]        = m.mesh.id;
            materials[m.material.id & 255u] = m.material.id;
            if (m.mesh.id != 0 && !assets.mesh(m.mesh.id)) (void)loadBuiltinCreature(assets, m.mesh.id);
            if (m.material.id != 0 && !assets.material(m.material.id)) (void)loadBuiltinCreature(assets, m.material.id);
        });
    }

    ecs::EntityId spawnCreature(Scene& scene, AssetDatabase& assets, const Vec3& position, f32 yawDegrees, bool walk, bool cape)
    {
        auto& reg = scene.registry();
        const ecs::EntityId root = scene.createEntity("Creature");
        scene.transform(root).position = position;
        scene.transform(root).rotation = Quat::fromEulerDegrees({ 0.0f, yawDegrees, 0.0f });
        const auto part = [&](const char* name, const char* mesh, const char* material) {
            const ecs::EntityId e = scene.createEntity(name, root);
            auto& r = reg.emplace<MeshRendererComponent>(e);
            r.mesh.id     = AssetDatabase::idFromPath(mesh);
            r.material.id = AssetDatabase::idFromPath(material);
            auto& s = reg.emplace<SkinnedMeshComponent>(e);
            s.skeleton.id  = AssetDatabase::idFromPath(kCreatureSkeleton);
            s.clip.id      = AssetDatabase::idFromPath(walk ? kCreatureWalk : kCreatureIdle);
            s.useAnimGraph = false;
            return e;
        };
        reg.emplace<FurComponent>(part("Creature Body", kCreatureMesh, kCreatureSkin));  // T13.3
        part("Creature Eyes", kCreatureEyesMesh, kCreatureEye);
        part("Creature Teeth", kCreatureTeeth, kCreatureEnamel);  // T13.6
        part("Creature Tongue", kCreatureTongue, kCreatureTongueSkin);
        if (cape)  // T13.5
        {
            static const std::string paint = [] { std::vector<f32> freedom; (void)makeCreatureCape(&freedom); return packClothPaint(freedom); }();
            auto& c = reg.emplace<ClothComponent>(part("Creature Cape", kCreatureCape, kClothMaterial));
            c.paint  = paint;
            c.margin = 0.05f;  // room for the fur
        }
        loadReferencedCreature(scene, assets);
        return root;
    }

    FurPoint creatureFur(const Vec3& position, const Vec3& normal, f32 chance)
    {
        const Vec3 p = position.x >= 0.0f ? position : Vec3{ -position.x, position.y, position.z };
        const Vec3 n = position.x >= 0.0f ? normal : Vec3{ -normal.x, normal.y, normal.z };
        const Vec3 q = p - kHead;
        f32 bare = bareFace(p);
        bare = (std::max)(sat(bare + (0.55f * (fbm3(p * 38.0f, 210, 2) - 0.5f) - 0.10f) * smooth(1.0f, 0.75f, bare)), barePalm(p, n));  // an uneven hairline
        if (q.x < 0.036f && std::fabs(q.y + 0.050f) < 0.022f && q.z > 0.0f) bare = 1.0f;  // the mouth, outside and inside
        const f32 inHead = smooth(-0.105f, -0.075f, q.y);

        // ---- direction ----
        Vec3 flow = Vec3{ 0.10f, -1.0f, -0.18f };                        // the trunk: down, and to the back
        flow = flow + Vec3{ 0.55f, 0.10f, 0.0f } * (smooth(1.16f, 1.26f, p.y) * smooth(1.36f, 1.30f, p.y) * smooth(0.02f, 0.06f, p.z) * smooth(0.16f, 0.08f, p.x));  // parted on the chest
        const Vec3 upper = (kElbow - kShoulder).normalized(), lower = (kWrist - kElbow).normalized(), hand = handFrame().u;
        const f32 along = Vec3::dot(p - kShoulder, (kWrist - kShoulder).normalized());
        const f32 arm = smooth(0.0f, 0.07f, along) * smooth(0.10f, 0.16f, p.x) * smooth(0.80f, 0.86f, p.y);
        const Vec3 armFlow = mix(mix(upper, lower, smooth(0.24f, 0.32f, along)), hand, smooth(0.52f, 0.57f, along)) + Vec3{ 0, -0.25f, -0.25f };
        flow = mix(flow, armFlow, arm);
        f32 tail = 0.0f;
        if (p.y < 0.93f && p.z < -0.085f)
        {
            f32 best = 1e9f;
            for (usize i = 0; i + 1 < kTail.size(); ++i)
            {
                const Vec3 ab = kTail[i + 1] - kTail[i];
                const f32 t = sat(Vec3::dot(p - kTail[i], ab) / ab.lengthSq());
                if (const f32 d = (p - kTail[i] - ab * t).length(); d < best) { best = d; tail = smooth(0.060f, 0.040f, d); if (tail > 0.0f) flow = mix(flow, ab.normalized(), tail); }
            }
        }
        if (inHead > 0.0f)
        {
            // away from the face, over the crown and down the neck; whiskers point down and out
            const Vec3 from = q - Vec3{ 0.0f, -0.020f, 0.120f };
            Vec3 away = from.normalized() + Vec3{ 0, -0.55f, 0 } * smooth(0.03f, -0.06f, q.z) + Vec3{ 0.15f, -0.45f, 0 } * smooth(0.0f, -0.04f, q.y);
            flow = mix(flow, away, inHead);
        }
        const f32 swirl = 7.0f;
        flow = flow.normalized() + Vec3{ noise3(p * swirl, 201) - 0.5f, noise3(p * swirl, 202) - 0.5f, noise3(p * swirl, 203) - 0.5f } * 0.55f
             + Vec3{ noise3(p * 60.0f, 204) - 0.5f, noise3(p * 60.0f, 205) - 0.5f, noise3(p * 60.0f, 206) - 0.5f } * 0.35f;
        flow.x *= smooth(0.0f, 0.022f, p.x);  // no parting where the two halves meet
        flow = flow - n * Vec3::dot(flow, n);

        // ---- length ----
        const f32 back = smooth(0.02f, -0.06f, p.z) * smooth(0.78f, 0.95f, p.y);
        const f32 front = smooth(0.015f, 0.06f, p.z) * smooth(0.80f, 0.90f, p.y) * smooth(1.38f, 1.30f, p.y) * (1.0f - arm);
        const f32 shoulders = smooth(1.22f, 1.32f, p.y) * smooth(1.46f, 1.40f, p.y);
        f32 length = 0.026f + 0.010f * back - 0.006f * front + 0.032f * shoulders * (1.0f - 0.6f * front);
        length = mix(length, 0.030f + 0.010f * smooth(0.28f, 0.42f, along), arm);
        length = mix(length, 0.011f, arm * smooth(0.50f, 0.555f, along));
        length = mix(length, 0.034f, tail);
        length = mix(length, 0.010f, smooth(0.14f, 0.05f, p.y));
        const f32 whiskers = inHead * smooth(0.02f, -0.03f, q.y) * smooth(0.03f, 0.055f, q.x) * smooth(-0.02f, 0.02f, q.z);
        const f32 crown = inHead * smooth(0.04f, 0.075f, q.y);
        length = mix(length, 0.026f + 0.020f * crown + 0.026f * whiskers, inHead);
        // short where the bare skin begins
        const f32 border = smooth(0.70f, 0.02f, bare);
        length *= (0.12f + 0.88f * border) * (0.72f + 0.42f * chance) * (0.88f + 0.24f * noise3(p * 32.0f, 207));

        FurPoint f{};
        f.density   = bare > 0.90f ? 0.0f : (1.0f - 0.35f * front) * smooth(0.90f, 0.35f, bare);
        f.length    = length;
        const f32 stand = 0.34f + 0.16f * crown + 0.12f * whiskers + 0.20f * tail + 0.10f * (chance - 0.5f);
        f.direction = (flow.lengthSq() > 1e-8f ? flow.normalized() : Vec3{ 0, -1, 0 }) + n * stand;
        if (position.x < 0.0f) f.direction.x = -f.direction.x;

        // ---- colour: brown gold, dark along the back, pale in front ----
        const f32 patch = noise3(p * 14.0f, 208), fine = noise3(p * 90.0f, 209);
        Vec3 c = mix(Vec3{ 0.255f, 0.130f, 0.046f }, Vec3{ 0.340f, 0.190f, 0.070f }, patch);
        c = mix(c, Vec3{ 0.120f, 0.060f, 0.026f }, back * (0.45f + 0.35f * patch));
        c = mix(c, Vec3{ 0.470f, 0.330f, 0.170f }, front * 0.70f);
        c = mix(c, Vec3{ 0.105f, 0.055f, 0.026f }, arm * smooth(0.40f, 0.56f, along) * 0.75f);
        c = mix(c, Vec3{ 0.105f, 0.055f, 0.026f }, tail * smooth(0.55f, 0.30f, p.y) * 0.8f);
        c = mix(c, Vec3{ 0.290f, 0.135f, 0.045f }, crown * 0.7f);
        c = mix(c, Vec3{ 0.560f, 0.430f, 0.260f }, whiskers * 0.85f);
        f.color = c * (0.72f + 0.36f * fine + 0.24f * chance);
        return f;
    }

    std::string checkCreatureFace()
    {
        const MeshData& m = creatureBody().mesh;
        if (m.morphs.size() != std::size(kExpressions)) return "expressions are missing";
        std::vector<Vec3> d(m.vertices.size());
        // Is the ball behind skin, seen from the front?
        const auto covered = [&](const Vec3& at) {
            for (usize i = 0; i < m.indices.size(); i += 3)
            {
                const u32 a = m.indices[i], b = m.indices[i + 1], c = m.indices[i + 2];
                if ((m.vertices[a].position - at).lengthSq() > 0.02f * 0.02f) continue;
                const Vec3 p = m.vertices[a].position + d[a] - at, q = m.vertices[b].position + d[b] - at, r = m.vertices[c].position + d[c] - at;
                const f32 u = q.x * r.y - q.y * r.x, v = r.x * p.y - r.y * p.x, w = p.x * q.y - p.y * q.x, sum = u + v + w;
                if (std::fabs(sum) > 1e-12f && u / sum >= -1e-4f && v / sum >= -1e-4f && w / sum >= -1e-4f && (u * p.z + v * q.z + w * r.z) / sum > 0.0f) return true;
            }
            return false;
        };
        for (usize t = 0; t < m.morphs.size(); ++t)
        {
            const MorphTarget& x = m.morphs[t];
            if (x.deltas.size() < 50) return std::format("'{}' moves nothing", x.name);
            // Where lids or lips fold a few normals turn over; more than that and the skin runs through itself.
            usize over = 0;
            for (const auto& e : x.deltas)
            {
                if (e.position.length() > 0.035f) return std::format("'{}' moves the skin {:.0f} mm", x.name, e.position.length() * 1000.0f);
                over += Vec3::dot(m.vertices[e.vertex].normal, m.vertices[e.vertex].normal + e.normal) < -0.2f;
            }
            ACH_LOG_INFO("Creature", "'{}': {} vertices, {} turned over.", x.name, x.deltas.size(), over);
            if (over * 50 > x.deltas.size()) return std::format("'{}' turns {} of {} vertices over", x.name, over, x.deltas.size());
        }
        for (const i32 side : { 1, -1 })
        {
            const auto ball = [&](f32 x, f32 y) { return Vec3{ static_cast<f32>(side) * (kEye.x + x), kEye.y + y, kEye.z + std::sqrt(kEyeRadius * kEyeRadius - x * x - y * y) }; };
            if (covered(ball(0.0f, 0.0f))) return "the open eye is covered";
            std::fill(d.begin(), d.end(), Vec3{});
            for (const auto& e : m.morphs[side > 0 ? 0 : 1].deltas) d[e.vertex] = e.position;
            for (i32 i = 0; i < 45; ++i)
            {
                const f32 x = static_cast<f32>(i % 5 - 2) * 0.0055f, y = static_cast<f32>(i / 5 - 4) * 0.0018f;
                if (!covered(ball(x, y))) return std::format("a gap between the shut lids at {:.1f} {:.1f} mm", x * 1000.0f, y * 1000.0f);
            }
            std::fill(d.begin(), d.end(), Vec3{});
        }
        return {};
    }

    std::string checkCreature()
    {
        const MeshData a = makeCreatureBody(2.5f), b = makeCreatureBody(2.5f);
        if (a.indices != b.indices || a.vertices.size() != b.vertices.size() || std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(Vertex)) != 0) return "not the same twice";
        if (a.indices.size() < 3000 || a.skinWeights.size() != a.vertices.size()) return "no body";
        for (const u32 i : a.indices) if (i >= a.vertices.size()) return "index out of range";
        Vec3 lo{ 9, 9, 9 }, hi{ -9, -9, -9 }, flux{};
        f64 volume = 0;
        for (usize i = 0; i < a.indices.size(); i += 3)
        {
            const Vec3 &p = a.vertices[a.indices[i]].position, &q = a.vertices[a.indices[i + 1]].position, &r = a.vertices[a.indices[i + 2]].position;
            const Vec3 g = Vec3::cross(q - p, r - p) * 0.5f;
            flux += g; volume += static_cast<f64>(Vec3::dot(p, g)) / 3.0;
        }
        if (flux.length() > 1e-3f) return std::format("the surface has holes ({:.4f} m2 open)", flux.length());
        if (volume < 0.035 || volume > 0.11) return std::format("volume {:.3f} m3", volume);
        for (usize i = 0; i < a.vertices.size(); ++i)
        {
            const Vertex& v = a.vertices[i];
            const SkinWeight& w = a.skinWeights[i];
            f32 sum = 0;
            for (u32 k = 0; k < 4; ++k) { sum += w.weights[k]; if (w.joints[k] >= BoneCount || w.weights[k] < 0.0f) return "bad bone weight"; }
            if (std::fabs(sum - 1.0f) > 1e-3f) return "weights do not add up to 1";
            if (v.uv.x < 0.0f || v.uv.x > 1.0f || v.uv.y < 0.0f || v.uv.y > 1.0f) return "a chart outside the atlas";
            if (std::fabs(v.normal.length() - 1.0f) > 0.01f || std::fabs(v.tangent.xyz().length() - 1.0f) > 0.01f || std::fabs(Vec3::dot(v.normal, v.tangent.xyz())) > 0.02f) return "bad frame";
            lo = { (std::min)(lo.x, v.position.x), (std::min)(lo.y, v.position.y), (std::min)(lo.z, v.position.z) };
            hi = { (std::max)(hi.x, v.position.x), (std::max)(hi.y, v.position.y), (std::max)(hi.z, v.position.z) };
        }
        if (std::fabs(lo.y) > 0.01f || hi.y < 1.55f || hi.y > 1.75f || std::fabs(lo.x + hi.x) > 0.02f) return std::format("size {:.2f} .. {:.2f} m", lo.y, hi.y);
        return {};
    }
}

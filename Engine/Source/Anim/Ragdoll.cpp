#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Physics/SimPhysics.h>
#include "../Physics/World.h"
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <unordered_map>

// T23.4: characters whose bodies were struck, fall, lie and stand up. The solver is in RagdollSolver.cpp.

namespace acheron::anim
{
    using namespace content;
    using namespace world;
    using ecs::EntityId;

    struct RagdollRuntime
    {
        enum class State : u8 { Off, Struck, Falling, Resting, Rising } state{ State::Off };
        std::shared_ptr<const RagdollModel> model;
        RagdollSim sim;
        DVec3 origin{};                         // of the simulation; its axes are those of the world
        // Asked for by code, done in the next update
        struct Push { Vec3 impulse{}; DVec3 at{}; };
        std::vector<Push> pushes;
        bool fall{ false }, stand{ false };
        Vec3 fallPush{};

        std::vector<BonePlace> now, before;     // by body, from `origin`; `before`: how the last frame ended
        DVec3 beforeOrigin{};
        bool known{ false };                    // `before` is
        Quat turnedBefore{ Quat::identity() };  // of the root body
        std::vector<bool> free;                 // by body: a blow moves it
        Pose base, lying, crouch, out;          // base: what bones without a body keep
        Pose shown;                             // the last frame of standing up
        Quat feet[2]{};                         // and of the feet
        std::vector<Quat> ways;                 // the crouch of the last frame, with the signs that decide which way round each joint turns
        Vec3 knees[4]{};                        // where the knees and elbows pointed in it, in the model; 0 = not known
        f32 time{ 0.0f }, still{ 0.0f }, seconds{ 1.6f };
        u64 riseClip{ 0 };
        Quat backTurn{ Quat::identity() };      // tried in the editor: from where it stands up to where its entity is
        Vec3 backMove{};
        bool onBack{ false };
        struct Seen { EntityId entity{ ecs::kNullEntity }; DVec3 at{}; Vec3 x{}, y{}; };
        std::vector<Seen> around;               // what it rests on
        u32 frame{ 0 };
        bool sayRest{ false }, sayStood{ false };
        u32 told[2]{};                          // blows and falls, for the statistics

        [[nodiscard]] bool down() const noexcept { return state == State::Falling || state == State::Resting || state == State::Rising; }
        [[nodiscard]] bool asked() const noexcept { return fall || stand || !pushes.empty(); }
    };
    using State = RagdollRuntime::State;

    RagdollRuntimeHandle::RagdollRuntimeHandle() noexcept = default;
    RagdollRuntimeHandle::~RagdollRuntimeHandle() noexcept = default;
    RagdollRuntimeHandle::RagdollRuntimeHandle(const RagdollRuntimeHandle&) noexcept : ptr(nullptr) {}
    RagdollRuntimeHandle& RagdollRuntimeHandle::operator=(const RagdollRuntimeHandle&) noexcept { ptr.reset(); return *this; }
    RagdollRuntimeHandle::RagdollRuntimeHandle(RagdollRuntimeHandle&&) noexcept = default;
    RagdollRuntimeHandle& RagdollRuntimeHandle::operator=(RagdollRuntimeHandle&&) noexcept = default;

    namespace
    {
        bool g_enabled = true;
        RagdollStats g_stats;
        std::vector<RagdollEvent> g_events;
        struct Trial { EntityId character{ ecs::kNullEntity }; const Scene* scene{ nullptr }; RagdollTrial what{ RagdollTrial::None }; RagdollComponent body; } g_trial;

        f32 smooth(f32 t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }
        f32 angleOf(const Quat& q) { return 2.0f * std::asin((std::min)(1.0f, Vec3{ q.x, q.y, q.z }.length())); }
        Vec3 flat(const Vec3& v) { return { v.x, 0.0f, v.z }; }

        template <typename F>
        void eachMesh(const Scene& scene, EntityId e, F&& fn)
        {
            if (scene.registry().has<SkinnedMeshComponent>(e)) fn(e);
            for (const EntityId c : scene.childrenOf(e)) if (!scene.registry().has<CharacterControllerComponent>(c)) eachMesh(scene, c, fn);
        }

        // The mesh with the most bodies stands for the character: its skin, not its clothes.
        const MeshAsset* bodyMesh(const Scene& scene, const AssetDatabase& assets, EntityId character, EntityId& mesh)
        {
            const MeshAsset* best = nullptr;
            usize most = 0;
            eachMesh(scene, character, [&](EntityId e) {
                const auto* mr = scene.registry().tryGet<MeshRendererComponent>(e);
                const u64 skeleton = scene.registry().get<SkinnedMeshComponent>(e).skeleton.id;
                const MeshAsset* m = mr ? assets.mesh(mr->mesh.id) : nullptr;
                if (m) if (const MeshAsset* whole = assets.mesh(bodyOfCovered(m->path))) m = whole;
                if (!m || m->cpuSkinWeights.empty() || scene.registry().has<ClothComponent>(e) || !assets.skeleton(skeleton)) return;
                if (const usize n = bodiesOf(assets, *m, skeleton, 0.80f).size(); n > most) { most = n; best = m; mesh = e; } });
            return best;
        }

        std::shared_ptr<const RagdollModel> modelFor(const Scene& scene, const AssetDatabase& assets, EntityId character, f32 mass, EntityId& mesh)
        {
            const MeshAsset* body = bodyMesh(scene, assets, character, mesh);
            if (!body) return nullptr;
            const u64 skeleton = scene.registry().get<SkinnedMeshComponent>(mesh).skeleton.id;
            const SkeletonAsset* skel = assets.skeleton(skeleton);
            const RigAsset* rig = assets.rig(skeleton);
            struct Kept { u64 rig{ 0 }; usize bones{ 0 }, points{ 0 }; std::shared_ptr<const RagdollModel> model; };
            static std::unordered_map<u64, Kept> kept;
            Kept& k = kept[(body->id * 0x9E3779B97F4A7C15ull) ^ skeleton ^ (static_cast<u64>(mass * 16.0f) << 40)];
            const u64 revision = rig ? rig->revision : 0;
            if (k.model && k.rig == revision && k.bones == skel->bones.size() && k.points == body->cpuSkinWeights.size()) return k.model;
            std::vector<const AnimClipAsset*> clips;
            for (const u64 id : assets.animClips())
            {
                const AnimClipAsset* c = assets.animClip(id);
                if (!c || c->tracks.empty()) continue;
                usize fits = 0;
                for (const BoneTrack& t : c->tracks) if (t.boneIndex >= 0 && static_cast<usize>(t.boneIndex) < skel->bones.size() && skel->bones[static_cast<usize>(t.boneIndex)].name == t.boneName) ++fits;
                if (fits * 10 >= c->tracks.size() * 9) clips.push_back(c);
            }
            k = { revision, skel->bones.size(), body->cpuSkinWeights.size(), std::make_shared<const RagdollModel>(makeRagdoll(*skel, bodiesOf(assets, *body, skeleton, 0.80f), clips, rig, mass)) };
            return k.model;
        }

        void placeOf(const Scene& scene, EntityId e, Mat4& linear, DVec3& at)
        {
            EntityId chain[32];
            u32 depth = 0;
            for (EntityId c = e; scene.isValid(c) && depth < 32; c = scene.parentOf(c)) chain[depth++] = c;
            linear = Mat4::identity();
            at = {};
            for (u32 i = depth; i-- > 0;)
            {
                const auto& t = scene.registry().get<TransformComponent>(chain[i]);
                at     = at + linear.transformVectorD(t.position);
                linear = t.local() * linear;
            }
            linear = linear.withTranslation({ 0, 0, 0 });
        }

        // ---- who hangs on what ----
        i32 bodyOfBone(const RagdollModel& m, i32 bone) { return bone >= 0 && static_cast<usize>(bone) < m.bodyOf.size() ? m.bodyOf[static_cast<usize>(bone)] : -1; }
        i32 legOf(const RagdollModel& m, i32 body)
        {
            for (i32 b = body; b >= 0; b = m.bodies[static_cast<usize>(b)].parent)
                for (i32 k = 0; k < 2; ++k) if (m.bodies[static_cast<usize>(b)].bone == m.limbs.legs[k].upper) return k;
            return -1;
        }
        i32 chestOf(const RagdollModel& m)
        {
            i32 arm = bodyOfBone(m, m.limbs.arms[0].upper), best = -1;
            for (i32 b = arm >= 0 ? m.bodies[static_cast<usize>(arm)].parent : -1; b > 0; b = m.bodies[static_cast<usize>(b)].parent)
                if (best < 0 || m.bodies[static_cast<usize>(b)].mass > m.bodies[static_cast<usize>(best)].mass) best = b;
            return best >= 0 ? best : 0;
        }

        std::string sayLying(const RagdollRuntime& rt, const DVec3& entity)
        {
            const Vec3 off = (rt.origin - entity).toFloat();
            std::string s = std::format("{}", rt.sim.count());
            for (u32 i = 0; i < rt.sim.count(); ++i)
            {
                const BonePlace p = rt.sim.bone(i);
                const Vec3 at = p.at + off;
                s += std::format(" {:.4f} {:.4f} {:.4f} {:.4f} {:.4f} {:.4f} {:.4f}", at.x, at.y, at.z, p.turn.x, p.turn.y, p.turn.z, p.turn.w);
            }
            return s;
        }
        bool readLying(const std::string& s, usize count, std::vector<BonePlace>& out)
        {
            std::vector<f32> v;
            for (const char *p = s.data(), *end = p + s.size(); p < end;)
            {
                f32 x = 0;
                const auto [next, ec] = std::from_chars(p, end, x);
                if (ec != std::errc{} || !std::isfinite(x)) return false;
                v.push_back(x);
                p = next < end ? next + 1 : next;
            }
            if (v.empty() || v[0] != static_cast<f32>(count) || v.size() != 1 + count * 7) return false;
            out.resize(count);
            for (usize i = 0; i < count; ++i) { const f32* f = &v[1 + i * 7]; out[i] = { { f[0], f[1], f[2] }, Quat{ f[3], f[4], f[5], f[6] }.normalized() }; }
            return true;
        }

        // ---- one character in one frame ----
        struct Job
        {
            EntityId character{ ecs::kNullEntity }, mesh{ ecs::kNullEntity };
            RagdollComponent* comp{ nullptr };
            RagdollRuntime* rt{ nullptr };
            const SkeletonAsset* skel{ nullptr };
            const AnimClipAsset* clip{ nullptr };
            const Pose* animated{ nullptr };
            std::vector<EntityId> meshes;
            Mat4 linear;
            DVec3 at{};                             // of the mesh
            Quat turn{ Quat::identity() };
            f32 scale{ 1.0f }, dt{ 0.0f };
            bool stays{ false };                    // tried in the editor: the entity keeps its place
            std::vector<RagdollObstacle> obstacles;
            std::vector<EntityId> who;              // by obstacle
            std::vector<RagdollGround> ground;
            Vec3 low{}, high{};
            DVec3 move{};                           // of the entity
            bool work{ false };
        };

        void turnInModel(const SkeletonAsset& skel, Pose& pose, const std::vector<Mat4>& model, i32 bone, const Quat& turn)
        {
            const i32 p = skel.bones[static_cast<usize>(bone)].parentIndex;
            pose.rotations[static_cast<usize>(bone)] = ((p >= 0 ? rotationOf(model[static_cast<usize>(p)]).conjugate() : Quat::identity()) * turn).normalized();
        }
        void moveHips(const SkeletonAsset& skel, Pose& pose, const std::vector<Mat4>& model, i32 hips, const Vec3& to)
        {
            const i32 p = skel.bones[static_cast<usize>(hips)].parentIndex;
            pose.positions[static_cast<usize>(hips)] = p >= 0 ? model[static_cast<usize>(p)].inverse().transformPoint(to) : to;
        }

        // The pose of the skeleton that puts its bodies where the simulation has them.
        void poseFromBodies(const Job& j, const Pose& base, Pose& out)
        {
            const RagdollModel& m = *j.rt->model;
            const SkeletonAsset& skel = *j.skel;
            out = base;
            static thread_local std::vector<Quat> turns;
            static thread_local std::vector<Vec3> places;
            turns.resize(skel.bones.size());
            places.resize(skel.bones.size());
            const Quat back = j.turn.conjugate();
            const Mat4 inverse = j.linear.inverse();
            const Vec3 off = (j.rt->origin - j.at).toFloat();
            for (usize i = 0; i < skel.bones.size(); ++i)
            {
                const i32 p = skel.bones[i].parentIndex, body = m.bodyOf[i];
                const Quat above = p >= 0 ? turns[static_cast<usize>(p)] : Quat::identity();
                if (body >= 0 && m.bodies[static_cast<usize>(body)].bone == static_cast<i32>(i))
                {
                    const BonePlace b = j.rt->sim.bone(static_cast<u32>(body));
                    turns[i] = (back * b.turn).normalized();
                    out.rotations[i] = (above.conjugate() * turns[i]).normalized();
                    if (body == 0 || p < 0 || m.bodyOf[static_cast<usize>(p)] < 0)
                    {
                        const Vec3 at = inverse.transformVector(b.at + off);
                        const Vec3 d = above.conjugate().rotate(at - (p >= 0 ? places[static_cast<usize>(p)] : Vec3{}));
                        out.positions[i] = d;
                    }
                }
                else turns[i] = (above * out.rotations[i]).normalized();
                places[i] = (p >= 0 ? places[static_cast<usize>(p)] : Vec3{}) + above.rotate(out.positions[i]);
            }
        }

        void bodiesOfPose(const Job& j, std::vector<BonePlace>& out)
        {
            const auto& model = j.rt->model->bodies;
            static thread_local std::vector<Mat4> m;
            computeModelMatrices(*j.skel, *j.animated, m);
            out.resize(model.size());
            const Vec3 off = (j.at - j.rt->origin).toFloat();
            for (usize i = 0; i < model.size(); ++i)
            {
                const Mat4& b = m[static_cast<usize>(model[i].bone)];
                out[i] = { j.linear.transformVector(b.getTranslation()) + off, (j.turn * rotationOf(b)).normalized() };
            }
        }

        i32 nearestBody(const RagdollSim& sim, const Vec3& p)
        {
            i32 best = 0;
            f32 least = 1e30f;
            for (u32 i = 0; i < sim.count(); ++i)
            {
                const f32 d = (sim.middle(i) - p).length() - sim.reach(i) * 0.6f;
                if (d < least) { least = d; best = static_cast<i32>(i); }
            }
            return best;
        }

        void pushStruck(RagdollRuntime& rt)
        {
            const RagdollModel& m = *rt.model;
            for (const RagdollRuntime::Push& p : rt.pushes)
            {
                const Vec3 at = (p.at - rt.origin).toFloat();
                i32 b = nearestBody(rt.sim, at);
                Vec3 impulse = p.impulse;
                if (b == 0)  // the hips keep walking: the back feels it
                {
                    f32 most = 0;
                    for (usize i = 1; i < m.bodies.size(); ++i) if (m.bodies[i].parent == 0 && legOf(m, static_cast<i32>(i)) < 0 && m.bodies[i].mass > most) { most = m.bodies[i].mass; b = static_cast<i32>(i); }
                    if (b == 0) continue;
                    impulse = impulse * 0.6f;
                }
                if (const i32 leg = legOf(m, b); leg >= 0)
                    for (usize i = 1; i < m.bodies.size(); ++i) if (legOf(m, static_cast<i32>(i)) == leg && !rt.free[i]) { rt.free[i] = true; rt.sim.holdStill(static_cast<u32>(i), false); }
                rt.sim.push(static_cast<u32>(b), impulse, at);
                rt.time = 0.0f;
            }
            rt.pushes.clear();
        }

        void beginStruck(Job& j)
        {
            RagdollRuntime& rt = *j.rt;
            rt.sim.begin(*rt.model, j.scale, rt.now);
            rt.free.assign(rt.model->bodies.size(), false);
            for (usize i = 0; i < rt.free.size(); ++i)
            {
                rt.free[i] = i > 0 && legOf(*rt.model, static_cast<i32>(i)) < 0;
                rt.sim.holdStill(static_cast<u32>(i), !rt.free[i]);
            }
            rt.turnedBefore = rt.now[0].turn;
            rt.state = State::Struck;
            rt.time  = 0.0f;
        }

        void beginFalling(Job& j)
        {
            RagdollRuntime& rt = *j.rt;
            const usize n = rt.model->bodies.size();
            std::vector<Vec3> v(n), w(n);
            const bool struck = rt.state == State::Struck;
            const Vec3 off = (rt.beforeOrigin - rt.origin).toFloat();
            if (rt.known && rt.before.size() == n && j.dt > 1e-4f)
                for (usize i = 0; i < n; ++i)
                {
                    const RagdollBody& b = rt.model->bodies[i];
                    const Vec3 c0 = rt.before[i].at + off + rt.before[i].turn.rotate(b.center) * j.scale, c1 = rt.now[i].at + rt.now[i].turn.rotate(b.center) * j.scale;
                    v[i] = (c1 - c0) / j.dt;
                    Quat d = rt.now[i].turn * rt.before[i].turn.conjugate();
                    if (d.w < 0.0f) d = { -d.x, -d.y, -d.z, -d.w };
                    w[i] = Vec3{ d.x, d.y, d.z } * (2.0f / j.dt);
                    if (struck) v[i] += rt.sim.velocity(static_cast<u32>(i));
                    if (v[i].length() > 10.0f) v[i] = v[i].normalized() * 10.0f;
                    if (w[i].length() > 15.0f) w[i] = w[i].normalized() * 15.0f;
                }
            rt.sim.begin(*rt.model, j.scale, rt.now, v, w);
            rt.base  = *j.animated;
            rt.state = State::Falling;
            ++rt.told[1];
            rt.time  = rt.still = 0.0f;
        }

        // On its feet, knees and back bent: half way between lying and standing.
        void makeCrouch(const SkeletonAsset& skel, const Limbs& limbs, const Pose& standing, Pose& out)
        {
            out = standing;
            static thread_local std::vector<Mat4> m;
            computeModelMatrices(skel, out, m);
            const auto place = [&](i32 b) { return m[static_cast<usize>(b)].getTranslation(); };
            Vec3 foot[2]{};
            Quat turn[2]{};
            for (i32 k = 0; k < 2; ++k) if (limbs.legs[k].whole()) { foot[k] = place(limbs.legs[k].end); turn[k] = rotationOf(m[static_cast<usize>(limbs.legs[k].end)]); }
            const Vec3 hips = place(limbs.hips), side = Vec3::cross({ 0, 1, 0 }, limbs.facing).normalized();
            const f32 floor = (std::min)(foot[0].y, foot[1].y), high = hips.y - floor;
            const Quat bow = Quat::fromAxisAngle(side, 0.85f);  // forward
            const Vec3 to{ hips.x - limbs.facing.x * high * 0.18f, floor + high * 0.52f, hips.z - limbs.facing.z * high * 0.18f };
            turnInModel(skel, out, m, limbs.hips, (bow * rotationOf(m[static_cast<usize>(limbs.hips)])).normalized());
            moveHips(skel, out, m, limbs.hips, to);
            for (i32 k = 0; k < 2; ++k) if (limbs.legs[k].whole()) placeLimb(skel, out, { limbs.legs[k], limbs.facing, foot[k], turn[k], 0.0f, 1.0f });
        }

        void mix(const Pose& a, const Pose& b, f32 t, Pose& out)
        {
            const usize n = (std::min)(a.boneCount(), b.boneCount());
            for (usize i = 0; i < n; ++i)
            {
                const Vec3 p = Vec3::lerp(a.positions[i], b.positions[i], t), s = Vec3::lerp(a.scales[i], b.scales[i], t);
                const Quat q = Quat::slerp(a.rotations[i], b.rotations[i], t);
                out.positions[i] = p; out.rotations[i] = q; out.scales[i] = s;
            }
        }

        // Between two turns, but always the way round it began. When they are half a turn apart and b moves, the shorter way changes from frame to frame.
        Quat turnOneWay(const Quat& a, Quat b, f32 t, Quat& way)
        {
            const auto dot = [](const Quat& x, const Quat& y) { return x.x * y.x + x.y * y.y + x.z * y.z + x.w * y.w; };
            const auto other = [](const Quat& q) { return Quat{ -q.x, -q.y, -q.z, -q.w }; };
            if (dot(b, way) < 0.0f) b = other(b);
            if (dot(b, a) < -0.7f) b = other(b);  // it went on so far that the other way is much shorter
            way = b;
            const f32 c = dot(a, b);
            if (c >= 0.0f) return Quat::slerp(a, b, t);
            const f32 whole = std::acos((std::max)(c, -1.0f)), s = std::sin(whole), x = std::sin((1.0f - t) * whole) / s, y = std::sin(t * whole) / s;
            return Quat{ a.x * x + b.x * y, a.y * x + b.y * y, a.z * x + b.z * y, a.w * x + b.w * y }.normalized();
        }
        void mixOneWay(const Pose& a, const Pose& b, f32 t, std::vector<Quat>& ways, Pose& out)
        {
            mix(a, b, t, out);
            const usize n = (std::min)(a.boneCount(), b.boneCount());
            if (ways.size() != n) ways.assign(a.rotations.begin(), a.rotations.begin() + static_cast<std::ptrdiff_t>(n));
            for (usize i = 0; i < n; ++i) out.rotations[i] = turnOneWay(a.rotations[i], b.rotations[i], t, ways[i]);
        }

        f32 lowestOf(const RagdollModel& model, const std::vector<Mat4>& m)  // below the ground of the entity, or 0
        {
            f32 low = 0.0f;
            for (const RagdollBody& b : model.bodies)
            {
                const Mat4& bone = m[static_cast<usize>(b.bone)];
                const Vec3 half = b.frame.rotate({ 0, b.halfLength, 0 });
                low = (std::min)(low, (std::min)(bone.transformPoint(b.center - half).y, bone.transformPoint(b.center + half).y) - b.radius * 0.8f);
            }
            return low;
        }

        constexpr f32 kGlideBack = 0.6f;

        // Where a knee goes when the leg lies along `leg`: it turns about the side axis of the hips, which is never along the leg. An elbow goes the other way.
        Vec3 kneeWay(const SkeletonAsset& skel, const std::vector<Mat4>& m, i32 trunk, const Vec3& facing, const Vec3& leg)
        {
            const Quat turned = rotationOf(m[static_cast<usize>(trunk)]) * rotationOf(skel.bones[static_cast<usize>(trunk)].inverseBindMatrix);
            const Vec3 way = Vec3::cross(leg, turned.rotate(Vec3::cross({ 0, 1, 0 }, facing)));
            return way;  // short when the two are nearly along each other: then it says little
        }
        // How far a knee is turned out of that way, about the leg. A stretched leg does not say: 0.
        f32 kneeTurn(const SkeletonAsset& skel, const std::vector<Mat4>& m, const Limbs::Limb& l, i32 trunk, const Vec3& facing)
        {
            const auto at = [&](i32 b) { return m[static_cast<usize>(b)].getTranslation(); };
            const Vec3 a = at(l.upper), b = at(l.middle), line = (at(l.end) - a).normalized(), off = b - a - line * Vec3::dot(b - a, line), way = kneeWay(skel, m, trunk, facing, line);
            const f32 sure = std::clamp((off.length() / (std::max)((b - a).length(), 1e-4f) - 0.05f) / 0.25f, 0.0f, 1.0f);
            return off.lengthSq() > 1e-10f ? sure * std::atan2(Vec3::dot(Vec3::cross(way, off), line), Vec3::dot(way, off)) : 0.0f;
        }
        // Carries a knee along with its leg, so it never flips, and turns it about the leg towards where it should be, not faster than a body can.
        Vec3 turnKnee(Vec3& knee, const Vec3& leg, const Vec3& wanted, f32 dt)
        {
            const Vec3 to = wanted - leg * Vec3::dot(wanted, leg);
            const Vec3 now = knee - leg * Vec3::dot(knee, leg);
            const f32 clear = std::clamp(to.length() * 2.0f, 0.0f, 1.0f);
            if (now.lengthSq() < 1e-4f) knee = clear > 0.0f ? to.normalized() : knee;
            else
            {
                knee = now.normalized();
                const f32 left = std::atan2(Vec3::dot(Vec3::cross(knee, to), leg), Vec3::dot(knee, to)), most = 7.0f * dt * clear;
                knee = Quat::fromAxisAngle(leg, std::clamp(left * (1.0f - std::exp(-12.0f * dt)), -most, most)).rotate(knee);
            }
            return knee;
        }

        // The end of a limb to a place, its knee or elbow to a side that is given: the mixed pose passes through stretched limbs, where it would flip.
        void reachFor(const SkeletonAsset& skel, Pose& pose, const std::vector<Mat4>& m, const Limbs::Limb& l, const Vec3& knee, const Vec3& to, const Quat& turn, f32 weight)
        {
            const usize three[3] = { static_cast<usize>(l.upper), static_cast<usize>(l.middle), static_cast<usize>(l.end) };
            const Quat was[3] = { pose.rotations[three[0]], pose.rotations[three[1]], pose.rotations[three[2]] };
            const Vec3 a = m[three[0]].getTranslation(), b = m[three[1]].getTranslation(), c = m[three[2]].getTranslation();
            (void)solveTwoBoneIK(skel, pose, l.upper, l.middle, l.end, to, (a + to) * 0.5f + knee * ((b - a).length() + (c - b).length()), 1.0f);
            static thread_local std::vector<Mat4> now;
            computeModelMatrices(skel, pose, now);
            const i32 p = skel.bones[three[2]].parentIndex;
            pose.rotations[three[2]] = (rotationOf(now[static_cast<usize>(p)]).conjugate() * turn).normalized();
            if (weight < 0.9999f) for (usize i = 0; i < 3; ++i) pose.rotations[three[i]] = Quat::slerp(was[i], pose.rotations[three[i]], weight);
        }
        // No bone goes further in a frame than `most`: then the whole pose goes only a part of the way.
        void slowDown(const SkeletonAsset& skel, const RagdollModel& model, const Pose& last, Pose& pose, f32 most)
        {
            static thread_local std::vector<Mat4> was, is;
            computeModelMatrices(skel, last, was);
            for (i32 round = 0; round < 4; ++round)
            {
                computeModelMatrices(skel, pose, is);
                f32 way = 0.0f;
                for (usize i = 0; i < is.size(); ++i) way = (std::max)(way, (is[i].getTranslation() - was[i].getTranslation()).length());
                if (way <= most)
                {
                    // A part of the way can lead a foot through the ground.
                    if (const f32 give = round > 0 ? (std::min)(lowestOf(model, was), -0.01f) - lowestOf(model, is) : 0.0f; give > 0.0f)
                        for (usize i = 0; i < skel.bones.size(); ++i) if (skel.bones[i].parentIndex < 0) pose.positions[i].y += (std::min)(give, most);
                    return;
                }
                mix(last, pose, most / way * 0.97f, pose);
            }
        }

        void rise(const Job& j)
        {
            RagdollRuntime& rt = *j.rt;
            const SkeletonAsset& skel = *j.skel;
            const Limbs& limbs = rt.model->limbs;
            Pose& out = rt.out;
            out = *j.animated;
            const f32 t = rt.time / rt.seconds;
            if (j.clip)
            {
                sampleClip(skel, *j.clip, (std::min)(rt.time, j.clip->duration), out);
                if (j.clip->rootMotion) stripRootMotionFromPose(skel, *j.clip, out, nullptr);
                mix(out, *j.animated, smooth((rt.time - rt.seconds + 0.25f) / 0.25f), out);
                mix(rt.lying, out, smooth(rt.time / 0.35f), out);
                return;
            }
            if (limbs.hips < 0 || !limbs.legs[0].whole() || !limbs.legs[1].whole()) { mix(rt.lying, *j.animated, smooth(t), out); return; }
            const f32 up = smooth((t - 0.45f) / 0.55f);
            makeCrouch(skel, limbs, *j.animated, rt.crouch);
            mixOneWay(rt.lying, rt.crouch, smooth(t / (rt.onBack ? 0.40f : 0.58f)), rt.ways, out);
            mix(out, *j.animated, up, out);

            static thread_local std::vector<Mat4> lying, standing, m;
            computeModelMatrices(skel, rt.lying, lying);
            computeModelMatrices(skel, *j.animated, standing);
            const auto spot = [](const std::vector<Mat4>& of, i32 b) { return of[static_cast<usize>(b)].getTranslation(); };
            if (rt.onBack)  // it sits up first; then the hips come over the feet
            {
                const f32 come = smooth((t - 0.20f) / 0.38f);
                computeModelMatrices(skel, rt.crouch, m);
                const Vec3 low = Vec3::lerp(spot(lying, limbs.hips), spot(m, limbs.hips), come);
                computeModelMatrices(skel, out, m);
                moveHips(skel, out, m, limbs.hips, Vec3::lerp(low, spot(m, limbs.hips), up));
            }
            // Nothing goes through the ground on the way: the hips give way. It may lie across a step, lower than where it will stand.
            const f32 sunk = lowestOf(*rt.model, lying) * (1.0f - smooth(t / 0.4f));
            const auto lift = [&] {
                computeModelMatrices(skel, out, m);
                const f32 give = (sunk - lowestOf(*rt.model, m)) * (1.0f - up);
                if (give > 1e-4f) moveHips(skel, out, m, limbs.hips, spot(m, limbs.hips) + Vec3{ 0, give, 0 });
                return give; };
            (void)lift();
            for (i32 k = 0; k < 2; ++k)  // the feet are drawn under it, one after the other
            {
                const f32 own = std::clamp((t - 0.06f * static_cast<f32>(k)) / 0.42f, 0.0f, 1.0f), s = smooth(own);
                const Vec3 from = spot(lying, limbs.legs[k].end), to = spot(standing, limbs.legs[k].end);
                Vec3 place = Vec3::lerp(from, to, s) + Vec3{ 0, std::sin(own * kPi) * 0.06f, 0 };
                place.y = (std::max)(place.y, to.y * s);
                const Vec3 leg = (place - spot(m, limbs.legs[k].upper)).normalized();
                const f32 will = kneeTurn(skel, standing, limbs.legs[k], limbs.hips, limbs.facing);
                const Vec3 knee = turnKnee(rt.knees[k], leg, Quat::fromAxisAngle(leg, will * smooth(t)).rotate(kneeWay(skel, m, limbs.hips, limbs.facing, leg)), j.dt);
                const Quat laid = rotationOf(lying[static_cast<usize>(limbs.legs[k].end)]);
                if (rt.time <= j.dt * 1.5f) rt.feet[k] = laid;
                const Quat turn = turnOneWay(laid, rotationOf(standing[static_cast<usize>(limbs.legs[k].end)]), s, rt.feet[k]);
                reachFor(skel, out, m, limbs.legs[k], knee, place, turn, 1.0f);
            }
            computeModelMatrices(skel, out, m);
            const f32 lean = smooth(t / 0.30f) * (1.0f - smooth((t - 0.38f) / 0.22f));  // the hands help until it is on its feet
            if (lean > 1e-3f)
                for (i32 k = 0; k < 2; ++k)
                {
                    const Limbs::Limb& a = limbs.arms[k];
                    if (!a.whole()) continue;
                    const Vec3 shoulder = spot(m, a.upper), hand = spot(m, a.end), hips = spot(m, limbs.hips);
                    const f32 reach = (spot(m, a.middle) - shoulder).length() + (hand - spot(m, a.middle)).length();
                    const Vec3 outward = flat(shoulder - hips - limbs.facing * Vec3::dot(shoulder - hips, limbs.facing));
                    Vec3 to = rt.onBack ? Vec3::lerp(shoulder, hips, 0.7f) - limbs.facing * reach * 0.25f : shoulder + limbs.facing * reach * 0.1f;
                    to = to + (outward.lengthSq() > 1e-6f ? outward.normalized() * reach * 0.22f : Vec3{});
                    to.y = 0.03f;
                    if (const Vec3 d = to - shoulder; d.length() > reach * 0.97f) to = shoulder + d.normalized() * reach * 0.97f;
                    const Vec3 along = (to - shoulder).normalized();
                    const Vec3 elbow = turnKnee(rt.knees[k + 2], along, -kneeWay(skel, m, skel.bones[static_cast<usize>(a.upper)].parentIndex, limbs.facing, along), j.dt);
                    reachFor(skel, out, m, a, elbow, to, rotationOf(m[static_cast<usize>(a.end)]), lean * 0.85f * (std::min)(1.0f, 0.5f * reach / (std::max)((to - hand).length(), 1e-3f)));
                }
            (void)lift();
        }

        // Where it stands: below its hips, looking where the clip or its own way up will take it.
        void beginRising(Job& j, Scene& scene, const AssetDatabase& assets)
        {
            RagdollRuntime& rt = *j.rt;
            const RagdollModel& m = *rt.model;
            const SkeletonAsset& skel = *j.skel;
            const i32 chest = chestOf(m), head = bodyOfBone(m, m.limbs.head);
            const Vec3 hips = rt.sim.middle(0), top = head >= 0 ? rt.sim.middle(static_cast<u32>(head)) : rt.sim.middle(static_cast<u32>(chest));
            const Quat rest = rotationOf(skel.bones[static_cast<usize>(m.bodies[static_cast<usize>(chest)].bone)].inverseBindMatrix.inverse());
            const Vec3 front = rt.sim.bone(static_cast<u32>(chest)).turn.rotate(rest.conjugate().rotate(m.limbs.facing));
            rt.onBack   = front.y > 0.0f;
            rt.riseClip = rt.onBack ? j.comp->standFromBack.id : j.comp->standFromFront.id;
            j.clip      = assets.animClip(rt.riseClip);
            rt.seconds  = j.clip ? (std::max)(j.clip->duration, 0.5f) : (std::max)(j.comp->standSeconds, 0.3f);
            const Mat4 linearWas = j.linear;
            const DVec3 atWas = j.at;
            {
                TransformComponent& tr = scene.transform(j.character);
                const TransformComponent trWas = tr;
                const Vec3 way = flat(rt.onBack ? hips - top : top - hips), looks = flat(j.linear.transformVector(m.limbs.facing));
                f32 turn = 0.0f;
                if (way.length() > 0.1f && looks.length() > 1e-3f) turn = std::atan2(way.x, way.z) - std::atan2(looks.x, looks.z);
                const bool top_ = !scene.isValid(scene.parentOf(j.character));
                if (top_)
                {
                    tr.rotation = (Quat::fromAxisAngle({ 0, 1, 0 }, turn) * tr.rotation).normalized();
                    if (auto* cc = scene.registry().tryGet<CharacterControllerComponent>(j.character); cc && !j.stays) { cc->yaw += turn; cc->faceYaw = cc->yaw; }
                    placeOf(scene, j.mesh, j.linear, j.at);
                    j.turn = rotationOf(j.linear);
                    static thread_local std::vector<Mat4> standing;
                    computeModelMatrices(skel, *j.animated, standing);
                    const Vec3 stands = m.limbs.hips >= 0 ? flat(j.linear.transformVector(standing[static_cast<usize>(m.limbs.hips)].getTranslation())) : Vec3{};
                    DVec3 to = rt.origin + DVec3(hips) - DVec3(stands) - (j.at - tr.position);
                    // The ground below the hips
                    const DVec3 from = rt.origin + DVec3(hips) + DVec3{ 0, 0.3, 0 };
                    f64 floor = rt.origin.y + rt.sim.lowest();
                    f32 h = 0;
                    Vec3 n{};
                    f64 found = -1e30;
                    if (groundFor(scene, from, h, n)) { if (h < from.y) found = h; }
                    else if (from.y > 0.0) found = 0.0;
                    physics::RayHit hit;
                    if (physics::SimPhysics::raycast(scene, from.toFloat(), { 0, -1, 0 }, 4.0f, hit, j.character, true)) found = (std::max)(found, static_cast<f64>(hit.point.y));
                    if (found > from.y - 1.5) floor = found;
                    to.y = floor;
                    const DVec3 by = to - tr.position;
                    tr.position = to;
                    j.at += by;
                }
                if (j.stays) tr = trWas;
            }
            poseFromBodies(j, rt.base, rt.lying);
            rt.shown = rt.lying;
            rt.ways.clear();
            {
                static std::vector<Mat4> lies;
                computeModelMatrices(skel, rt.lying, lies);
                for (i32 k = 0; k < 4; ++k)
                {
                    const Limbs::Limb& l = k < 2 ? m.limbs.legs[k] : m.limbs.arms[k - 2];
                    rt.knees[k] = {};
                    if (!l.whole()) continue;
                    const auto at = [&](i32 b) { return lies[static_cast<usize>(b)].getTranslation(); };
                    const Vec3 line = (at(l.end) - at(l.upper)).normalized(), off = at(l.middle) - at(l.upper), side = off - line * Vec3::dot(off, line);
                    if (side.length() > off.length() * 0.05f) rt.knees[k] = side.normalized();
                }
            }
            if (j.stays)
            {
                rt.backTurn = (rotationOf(linearWas).conjugate() * j.turn).normalized();
                rt.backMove = linearWas.inverse().transformVector((j.at - atWas).toFloat());
                j.linear = linearWas;
                j.at     = atWas;
                j.turn   = rotationOf(linearWas);
            }
            rt.state = State::Rising;
            rt.time  = 0.0f;
        }

        // ---- what is around ----
        void gatherAround(Scene& scene, std::vector<Job>& jobs)
        {
            auto& reg = scene.registry();
            static std::vector<Job*> want;
            want.clear();
            for (Job& j : jobs)
            {
                if (!j.work) continue;
                j.obstacles.clear();
                j.who.clear();
                j.low = Vec3(1e30f); j.high = Vec3(-1e30f);
                const RagdollSim& sim = j.rt->sim;
                j.ground.assign(sim.count(), {});
                for (u32 i = 0; i < sim.count(); ++i)
                {
                    const Vec3 c = sim.middle(i);
                    const f32 r = sim.reach(i) + sim.velocity(i).length() * j.dt + 0.15f;
                    for (i32 a = 0; a < 3; ++a) { j.low[a] = (std::min)(j.low[a], c[a] - r); j.high[a] = (std::max)(j.high[a], c[a] + r); }
                    const DVec3 at = j.rt->origin + DVec3(c);
                    f32 h = 0;
                    Vec3 n{ 0, 1, 0 };
                    const bool land = groundFor(scene, at, h, n);
                    if (!land) { h = 0.0f; n = { 0, 1, 0 }; }
                    // Well below it: in a cave. That ground is a ceiling.
                    if (at.y > static_cast<f64>(h) - 0.6) j.ground[i] = { static_cast<f32>(static_cast<f64>(h) - j.rt->origin.y), n };
                }
                want.push_back(&j);
            }
            if (want.empty()) return;
            const auto add = [&](Job& j, EntityId e, RagdollObstacle o, const DVec3& center, f32 bound) {
                const Vec3 c = (center - j.rt->origin).toFloat();
                for (i32 a = 0; a < 3; ++a) if (c[a] + bound < j.low[a] || c[a] - bound > j.high[a]) return;
                if (j.character == e || scene.isAncestor(j.character, e)) return;
                o.center = c;
                j.obstacles.push_back(o);
                j.who.push_back(e); };
            reg.each<ColliderComponent, TransformComponent>([&](EntityId e, const ColliderComponent& col, const TransformComponent& tr) {
                if (col.isTrigger || reg.has<CharacterControllerComponent>(e)) return;
                Vec3 scale = tr.scale;
                DVec3 at = tr.position;
                Quat turn = tr.rotation;
                for (EntityId p = scene.parentOf(e); scene.isValid(p); p = scene.parentOf(p))
                {
                    const TransformComponent& pt = reg.get<TransformComponent>(p);
                    at = pt.position + DVec3(pt.rotation.rotate(at.toFloat() * pt.scale));
                    turn = pt.rotation * turn;
                    scale = scale * pt.scale;
                }
                const Vec3 s{ (std::max)(std::abs(scale.x), 0.01f), (std::max)(std::abs(scale.y), 0.01f), (std::max)(std::abs(scale.z), 0.01f) };
                RagdollObstacle o;
                turn = turn.normalized();
                for (i32 a = 0; a < 3; ++a) { Vec3 x{}; x[a] = 1.0f; o.axes[a] = turn.rotate(x); }
                f32 bound = 0;
                if (col.shape == ColliderShape::Box) { o.kind = RagdollObstacle::Kind::Box; o.half = col.halfExtents * s; bound = o.half.length(); }
                else if (col.shape == ColliderShape::Hull || col.shape == ColliderShape::Mesh)  // T25.1
                {
                    const auto held = std::make_shared<physics::HeldShape>();
                    physics::ShapeHold hold;
                    const auto* rb = reg.tryGet<RigidBodyComponent>(e);
                    physics::makeShape(scene, e, col, at, turn, scale, at, rb && rb->bodyType == RigidBodyType::Dynamic, held->shape, hold);
                    held->hull = std::move(hold.hull);
                    held->mesh = std::move(hold.mesh);
                    const AABB& b = held->shape.bounds;
                    o.kind   = RagdollObstacle::Kind::Shape;
                    o.radius = bound = Vec3::max(b.max, -b.min).length();
                    o.shape  = held;
                    if (rb) { o.velocity = rb->linearVelocity; o.moves = rb->bodyType == RigidBodyType::Dynamic; }
                    for (Job* j : want) add(*j, e, o, at, bound);
                    return;
                }
                else
                {
                    o.kind   = col.shape == ColliderShape::Sphere ? RagdollObstacle::Kind::Ball : RagdollObstacle::Kind::Capsule;
                    o.radius = col.radius * (std::max)({ s.x, s.y, s.z });
                    o.halfHeight = o.kind == RagdollObstacle::Kind::Ball ? 0.0f : (std::max)(0.0f, col.height * s.y * 0.5f - o.radius);
                    bound = o.radius + o.halfHeight;
                }
                if (const auto* rb = reg.tryGet<RigidBodyComponent>(e)) { o.velocity = rb->linearVelocity; o.moves = rb->bodyType == RigidBodyType::Dynamic; }
                const DVec3 center = at + DVec3(turn.rotate(col.offset * s));
                for (Job* j : want) add(*j, e, o, center, bound); });
            reg.each<CharacterControllerComponent, TransformComponent>([&](EntityId e, const CharacterControllerComponent& cc, const TransformComponent& tr) {
                if (cc.down > 0.0f || scene.isValid(scene.parentOf(e))) return;
                RagdollObstacle o;
                o.kind = RagdollObstacle::Kind::Capsule;
                o.radius = cc.radius * 0.8f;
                o.halfHeight = (std::max)(0.0f, cc.height * 0.5f - o.radius);
                o.velocity = flat(cc.velocity);
                o.soft = true;
                for (Job* j : want) add(*j, e, o, tr.position + DVec3{ 0.0, cc.height * 0.5, 0.0 }, o.radius + o.halfHeight); });
        }

        std::vector<RagdollRuntime::Seen> seenBy(const Job& j)
        {
            std::vector<RagdollRuntime::Seen> out;
            for (usize i = 0; i < j.obstacles.size(); ++i)
                if (!j.obstacles[i].soft) out.push_back({ j.who[i], j.rt->origin + DVec3(j.obstacles[i].center), j.obstacles[i].axes[0], j.obstacles[i].axes[1] });
            return out;
        }
        bool sameAround(const std::vector<RagdollRuntime::Seen>& a, const std::vector<RagdollRuntime::Seen>& b)
        {
            if (a.size() != b.size()) return false;
            for (usize i = 0; i < a.size(); ++i)
                if (a[i].entity != b[i].entity || (a[i].at - b[i].at).lengthSq() > 9e-6 || (a[i].x - b[i].x).lengthSq() + (a[i].y - b[i].y).lengthSq() > 9e-6f) return false;
            return true;
        }

        void simulate(Job& j)
        {
            RagdollRuntime& rt = *j.rt;
            const RagdollComponent& c = *j.comp;
            RagdollSim::Settings set;
            rt.time += j.dt;
            switch (rt.state)
            {
            case State::Struck:
            {
                const Quat turned = (rt.now[0].turn * rt.turnedBefore.conjugate()).normalized();
                rt.turnedBefore = rt.now[0].turn;
                rt.sim.follow(rt.now, turned, rt.time > 0.7f ? std::exp(-7.0f * j.dt) : 1.0f);
                pushStruck(rt);
                set.gravity  = {};
                set.contacts = false;
                set.tension  = c.strength;
                set.drag     = 1.2f * 2.0f * kPi * c.strength;  // nearly no swinging back
                set.damping  = 0.0f;
                rt.sim.step(j.dt, set, {}, {});
                if (j.dt > 0.0f && rt.time > 0.15f && rt.sim.away() < 0.004f) rt.state = State::Off;
                poseFromBodies(j, *j.animated, rt.out);
                break;
            }
            case State::Falling:
            {
                for (const RagdollRuntime::Push& p : rt.pushes)
                {
                    const Vec3 at = (p.at - rt.origin).toFloat();
                    rt.sim.push(static_cast<u32>(nearestBody(rt.sim, at)), p.impulse, at);
                    rt.still = 0.0f;
                }
                rt.pushes.clear();
                set.tension = c.muscles + (std::max)(c.strength * 0.6f - c.muscles, 0.0f) * (1.0f - smooth(rt.time / 0.5f));
                set.damping = 1.5f + 1.5f * std::clamp(rt.time - 2.0f, 0.0f, 6.0f);
                rt.sim.step(j.dt, set, j.obstacles, j.ground);
                const f32 speed = rt.sim.fastest();
                rt.still = speed < 0.10f + 0.05f * std::clamp(rt.time - 3.0f, 0.0f, 8.0f) ? rt.still + j.dt : 0.0f;
                if (rt.still > 0.35f)
                {
                    rt.state   = State::Resting;
                    rt.around  = seenBy(j);
                    rt.sayRest = true;
                }
                poseFromBodies(j, rt.base, rt.out);
                break;
            }
            case State::Resting: poseFromBodies(j, rt.base, rt.out); break;
            case State::Rising:
                rise(j);
                if (rt.shown.boneCount() == rt.out.boneCount()) slowDown(*j.skel, *rt.model, rt.shown, rt.out, j.dt * (6.5f + 30.0f * smooth((rt.time / rt.seconds - 0.8f) / 0.2f)));
                rt.shown = rt.out;
                if (j.stays)  // and glides back to its place
                {
                    const f32 left = 1.0f - smooth((rt.time - rt.seconds) / kGlideBack);
                    const Quat turn = Quat::slerp(Quat::identity(), rt.backTurn, left);
                    for (usize i = 0; i < j.skel->bones.size(); ++i)
                        if (j.skel->bones[i].parentIndex < 0) { rt.out.positions[i] = turn.rotate(rt.out.positions[i]) + rt.backMove * left; rt.out.rotations[i] = (turn * rt.out.rotations[i]).normalized(); }
                }
                if (rt.time >= rt.seconds + (j.stays ? kGlideBack : 0.0f)) {
 rt.state = State::Off; rt.sayStood = true; }
                break;
            case State::Off: return;
            }
        }
    }

    // =====================================================================================
    bool ragdollsEnabled() noexcept { return g_enabled; }
    void setRagdollsEnabled(bool enabled) noexcept { g_enabled = enabled; }
    const RagdollStats& lastRagdollStats() noexcept { return g_stats; }
    const RagdollSim& ragdollSim(const RagdollRuntime& runtime) noexcept { return runtime.sim; }
    const std::vector<RagdollEvent>& ragdollEvents() noexcept { return g_events; }

    namespace
    {
        RagdollRuntime* runtimeOf(Scene& scene, EntityId character)
        {
            if (!g_enabled || !scene.isValid(character)) return nullptr;
            auto* c = scene.registry().tryGet<RagdollComponent>(character);
            if (!c || !c->enabled) return nullptr;
            bool any = false;
            eachMesh(scene, character, [&](EntityId) { any = true; });
            if (!any) return nullptr;
            if (!c->runtime.ptr) c->runtime.ptr = std::make_unique<RagdollRuntime>();
            return c->runtime.ptr.get();
        }
        bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
    }
    bool pushBody(Scene& scene, EntityId character, const Vec3& impulse, const DVec3& at)
    {
        RagdollRuntime* rt = runtimeOf(scene, character);
        if (!rt || !finite(impulse) || !finite(at.toFloat())) return false;
        if (rt->state != State::Rising && rt->pushes.size() < 16) { rt->pushes.push_back({ impulse, at }); ++rt->told[0]; }
        return true;
    }
    bool fallDown(Scene& scene, EntityId character, const Vec3& impulse)
    {
        RagdollRuntime* rt = runtimeOf(scene, character);
        if (!rt || !finite(impulse)) return false;
        rt->fall = true;
        rt->stand = false;
        rt->fallPush = impulse;
        return true;
    }
    bool standUp(Scene& scene, EntityId character)
    {
        RagdollRuntime* rt = runtimeOf(scene, character);
        if (!rt || (!rt->down() && !rt->fall)) return false;
        if (rt->state != State::Rising) rt->stand = true;
        return true;
    }
    bool isDown(const Scene& scene, EntityId character)
    {
        const auto* c = scene.isValid(character) ? scene.registry().tryGet<RagdollComponent>(character) : nullptr;
        return c && c->runtime.ptr && (c->runtime.ptr->down() || c->runtime.ptr->fall);
    }

    void tryRagdoll(EntityId character, RagdollTrial what)
    {
        if (g_trial.character != character) { g_trial.body = {}; g_trial.scene = nullptr; }
        g_trial.character = character;
        g_trial.what = what;
    }
    const RagdollModel* ragdollModel(const Scene& scene, const AssetDatabase& assets, EntityId character, EntityId* mesh)
    {
        EntityId found = ecs::kNullEntity;
        const auto* c = scene.registry().tryGet<RagdollComponent>(character);
        const auto m = modelFor(scene, assets, character, c ? c->mass : 0.0f, found);
        if (mesh) *mesh = found;
        return m.get();
    }

    bool ragdollBusy(const RagdollComponent& c) noexcept
    {
        const RagdollRuntime* rt = c.runtime.ptr.get();
        return !c.lying.empty() || (rt && (rt->state != State::Off || rt->asked()));
    }

    void updateSceneRagdolls(Scene& scene, const AssetDatabase& assets, f32 dt, bool inPlayMode, JobSystem* jobSystem)
    {
        g_events.clear();
        g_stats.struck = g_stats.falling = g_stats.resting = g_stats.rising = 0;
        g_stats.lastCpuMs = 0.0f;
        auto& reg = scene.registry();
        static std::vector<Job> jobs;
        jobs.clear();
        dt = (std::min)(dt, 0.05f);

        const auto take = [&](EntityId e, RagdollComponent& c, bool stays) {
            RagdollRuntime* rt = c.runtime.ptr.get();
            if (!rt && !c.lying.empty()) { c.runtime.ptr = std::make_unique<RagdollRuntime>(); rt = c.runtime.ptr.get(); }  // from a saved game
            if (!rt || (rt->state == State::Off && !rt->asked() && c.lying.empty())) return;
            Job j;
            j.character = e;
            j.comp = &c;
            j.rt = rt;
            j.stays = stays;
            const auto model = modelFor(scene, assets, e, c.mass, j.mesh);
            if (!model || model->bodies.empty()) { *rt = {}; c.lying.clear(); return; }
            const SkinnedMeshComponent& sk = reg.get<SkinnedMeshComponent>(j.mesh);
            j.skel = assets.skeleton(sk.skeleton.id);
            j.animated = evaluatedPose(sk);
            if (!j.animated || j.animated->boneCount() != j.skel->bones.size()) return;
            j.dt = sk.hold > 0.0f ? 0.0f : dt;  // hit stop holds this, too
            eachMesh(scene, e, [&](EntityId m) { j.meshes.push_back(m); });
            placeOf(scene, j.mesh, j.linear, j.at);
            j.turn = rotationOf(j.linear);
            j.scale = j.linear.transformVector({ 0, 1, 0 }).length();
            if (!(j.scale > 1e-4f)) return;
            if (rt->model != model)  // made anew: another rig, or the first time
            {
                if (rt->state != State::Off) { const RagdollRuntime old = std::move(*rt); *rt = {}; rt->pushes = old.pushes; rt->fall = old.fall || old.state == State::Falling || old.state == State::Resting; }
                rt->model = model;
            }

            const auto rebase = [&] { rt->origin = { std::round(j.at.x), std::round(j.at.y), std::round(j.at.z) }; };
            if (rt->state == State::Off && !c.lying.empty())
            {
                rt->origin = scene.transform(e).position;
                if (readLying(c.lying, model->bodies.size(), rt->now))
                {
                    rt->sim.begin(*model, j.scale, rt->now);
                    rt->base  = *j.animated;
                    rt->state = State::Falling;
                    rt->time  = 1.0f;
                    rt->still = 0.0f;
                }
                else { c.lying.clear(); return; }
            }
            if (rt->state == State::Off || rt->state == State::Struck)
            {
                if (rt->state == State::Off) rebase();
                bodiesOfPose(j, rt->now);
                if (rt->state == State::Off && !rt->known && (rt->fall || !rt->pushes.empty()))
                {
                    // One frame to see how fast it moves
                    rt->before = rt->now;
                    rt->beforeOrigin = rt->origin;
                    rt->known = true;
                    rt->stand = false;
                    return;
                }
                if (j.dt <= 0.0f && rt->state == State::Off) return;
                if (rt->state == State::Struck && (rt->sim.middle(0) - rt->now[0].at).lengthSq() > 400.0f) { rt->pushes.clear(); rt->state = State::Off; return; }  // put somewhere else
                if (rt->fall)
                {
                    if (rt->state == State::Struck)
                    {
                        rt->sim.follow(rt->now, Quat::identity(), 1.0f);
                        for (u32 i = 0; i < rt->sim.count(); ++i) rt->now[i] = rt->sim.bone(i);
                    }
                    beginFalling(j);
                    if (rt->fallPush.lengthSq() > 0.0f)
                    {
                        const u32 chest = static_cast<u32>(chestOf(*model));
                        rt->sim.push(chest, rt->fallPush, rt->sim.middle(chest) + Vec3{ 0, rt->sim.reach(chest) * 0.3f, 0 });
                    }
                    if (!stays) c.lying = sayLying(*rt, scene.transform(e).position);
                    rt->fall = false;
                }
                else if (rt->state == State::Off) { if (rt->pushes.empty()) { rt->stand = false; return; } beginStruck(j); }
            }
            if (rt->state == State::Resting && (rt->fall || !rt->pushes.empty())) { rt->state = State::Falling; rt->time = 1.0f; rt->still = 0.0f; }
            if (rt->down()) rt->fall = false;
            if (rt->stand && (rt->state == State::Falling || rt->state == State::Resting)) beginRising(j, scene, assets);
            rt->stand = false;
            if (rt->state == State::Rising) { j.clip = assets.animClip(rt->riseClip); rt->pushes.clear(); }
            ++rt->frame;
            if (const auto* n = !stays && rt->down() ? reg.tryGet<NetworkComponent>(j.character) : nullptr; n && n->lies)  // T25.8
            {
                const DVec3 to = n->liesAt - scene.transform(j.character).position;
                if (const Vec3 flat{ static_cast<f32>(to.x), 0.0f, static_cast<f32>(to.z) }; flat.length() > 0.01f) rt->origin += DVec3(flat * (flat.length() > 4.0f ? 1.0f : 1.0f - std::exp(-5.0f * j.dt)));
            }
            j.work = rt->state == State::Falling || (rt->state == State::Resting && rt->frame % 8 == 0);
            jobs.push_back(std::move(j)); };

        if (!g_enabled)
        {
            reg.each<RagdollComponent>([&](EntityId, RagdollComponent& c) { if (c.runtime.ptr) { c.runtime.ptr.reset(); c.lying.clear(); } });
            g_trial = {};
            return;
        }
        const auto began = std::chrono::steady_clock::now();
        if (inPlayMode)
        {
            reg.each<RagdollComponent>([&](EntityId e, RagdollComponent& c) {
                if (c.enabled && !c.runtime.prepared)
                {
                    c.runtime.prepared = true;
                    EntityId mesh = ecs::kNullEntity;
                    (void)modelFor(scene, assets, e, c.mass, mesh);
                }
                if (c.enabled) take(e, c, false);
                else if (c.runtime.ptr) { c.runtime.ptr.reset(); c.lying.clear(); } });
            g_trial = {};
        }
        else if (g_trial.character != ecs::kNullEntity)
        {
            if (!scene.isValid(g_trial.character) || (g_trial.scene && g_trial.scene != &scene)) { if (g_trial.scene == &scene || !g_trial.scene) g_trial = {}; }
            else
            {
                RagdollComponent& body = g_trial.body;
                if (!g_trial.scene) { g_trial.scene = &scene; if (const auto* own = reg.tryGet<RagdollComponent>(g_trial.character)) body = *own; body.lying.clear(); }
                if (!body.runtime.ptr) body.runtime.ptr = std::make_unique<RagdollRuntime>();
                RagdollRuntime& rt = *body.runtime.ptr;
                EntityId mesh = ecs::kNullEntity;
                if (g_trial.what == RagdollTrial::Push)
                {
                    if (const auto m = modelFor(scene, assets, g_trial.character, body.mass, mesh))
                    {
                        // From the front against one shoulder, or whatever is there when it lies
                        const auto& sk = reg.get<SkinnedMeshComponent>(mesh);
                        Mat4 linear; DVec3 at;
                        placeOf(scene, mesh, linear, at);
                        const i32 arm = m->limbs.arms[0].upper >= 0 ? m->limbs.arms[0].upper : m->bodies.empty() ? -1 : m->bodies.back().bone;
                        if (arm >= 0 && static_cast<usize>(arm) < sk.boneModelMatrices.size())
                            rt.pushes.push_back({ linear.transformVector(-m->limbs.facing).normalized() * (m->mass * 0.35f), at + DVec3(linear.transformVector(sk.boneModelMatrices[static_cast<usize>(arm)].getTranslation())) });
                    }
                }
                if (g_trial.what == RagdollTrial::Fall && !rt.down()) rt.fall = true;
                if (g_trial.what == RagdollTrial::StandUp) rt.stand = true;
                g_trial.what = RagdollTrial::None;
                take(g_trial.character, body, true);
                if (rt.state == State::Off && !rt.asked()) g_trial = {};
            }
        }
        if (jobs.empty()) return;

        gatherAround(scene, jobs);
        for (Job& j : jobs)
            if (j.work && j.rt->state == State::Resting && !sameAround(j.rt->around, seenBy(j))) { j.rt->state = State::Falling; j.rt->time = 1.0f; j.rt->still = 0.0f; }

        const auto run = [&](usize begin, usize end) {
            for (usize i = begin; i < end; ++i)
            {
                Job& j = jobs[i];
                RagdollRuntime& rt = *j.rt;
                simulate(j);
                const bool own = rt.state != State::Off || rt.sayStood;
                if (own && rt.down() && !j.stays && rt.state != State::Rising)
                {
                    // The entity goes with the hips; its feet are where the body touches the ground.
                    const DVec3 hips = rt.origin + DVec3(rt.sim.middle(0));
                    j.move = { hips.x - j.at.x, 0.0, hips.z - j.at.z };
                    const f64 wanted = rt.origin.y + rt.sim.lowest() - j.at.y;
                    j.move.y = wanted * (1.0 - std::exp(-12.0 * j.dt));
                }
                if (rt.state != State::Off)
                {
                    if (j.move.lengthSq() > 0.0) { j.at += j.move; poseFromBodies(j, rt.base, rt.out); }
                    writePose(scene, assets, j.meshes, *j.skel, rt.out);
                }
            } };
        if (jobSystem && jobs.size() > 1) jobSystem->parallelFor(jobs.size(), 1, run, jobSystem->frameThreads()); else run(0, jobs.size());

        for (Job& j : jobs)
        {
            RagdollRuntime& rt = *j.rt;
            if (j.move.lengthSq() > 0.0)
            {
                Vec3 local = j.move.toFloat();
                if (const EntityId p = scene.parentOf(j.character); scene.isValid(p)) { Mat4 l; DVec3 at; placeOf(scene, p, l, at); local = l.inverse().transformVector(local); }
                scene.transform(j.character).position += DVec3(local);
            }
            if (!j.stays)
                if (auto* cc = reg.tryGet<CharacterControllerComponent>(j.character)) cc->down = rt.down() ? 0.25f : 0.0f;
            if (rt.state == State::Falling)
                for (usize i = 0; i < j.obstacles.size(); ++i)
                {
                    const RagdollObstacle& o = j.obstacles[i];
                    auto* rb = o.moves && o.pushed > 0.0f && !j.stays ? reg.tryGet<RigidBodyComponent>(j.who[i]) : nullptr;
                    if (!rb) continue;
                    const f32 mass = physics::SimPhysics::mass(scene, j.who[i]);
                    const Vec3 change = o.push / mass;
                    if (change.length() < (rb->sleeping ? 0.1f : 0.002f)) continue;
                    rb->linearVelocity += change.length() > 4.0f ? change.normalized() * 4.0f : change;
                    if (!rb->freezeRotation)
                    {
                        const f32 r = (std::max)(o.kind == RagdollObstacle::Kind::Box ? o.half.length() * 0.7f : o.radius, 0.05f);
                        Vec3 spin = Vec3::cross(o.pushAt / o.pushed - o.center, o.push) / (mass * r * r * 0.5f);
                        if (spin.length() > 6.0f) spin = spin.normalized() * 6.0f;
                        rb->angularVelocity += spin;
                    }
                    rb->sleeping = false;
                }
            g_stats.blows += std::exchange(rt.told[0], 0u);
            g_stats.falls += std::exchange(rt.told[1], 0u);
            if (rt.sayRest)
            {
                rt.sayRest = false;
                if (!j.stays) { j.comp->lying = sayLying(rt, scene.transform(j.character).position); g_events.push_back({ j.character, false }); }
            }
            if (rt.sayStood)
            {
                rt.sayStood = false;
                ++g_stats.stood;
                j.comp->lying.clear();
                if (!j.stays) g_events.push_back({ j.character, true });
            }
            if (rt.state == State::Off) { rt.known = false; rt.pushes.clear(); }
            else if (rt.state == State::Struck)
            {
                rt.before.resize(rt.sim.count());
                for (u32 i = 0; i < rt.sim.count(); ++i) rt.before[i] = rt.sim.bone(i);
                rt.beforeOrigin = rt.origin;
                rt.known = true;
            }
            else if (const Vec3 h = rt.sim.middle(0); rt.state == State::Falling && h.lengthSq() > 64.0f * 64.0f)
            {
                const DVec3 by{ std::round(h.x), std::round(h.y), std::round(h.z) };
                rt.origin += by;
                rt.sim.move(-by.toFloat());
            }
            switch (rt.state)
            {
            case State::Struck:  ++g_stats.struck; break;
            case State::Falling: ++g_stats.falling; break;
            case State::Resting: ++g_stats.resting; break;
            case State::Rising:  ++g_stats.rising; break;
            default: break;
            }
        }
        g_stats.lastCpuMs = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - began).count();
        if (g_stats.struck + g_stats.falling + g_stats.rising > 0) { ++g_stats.frames; g_stats.cpuMs += g_stats.lastCpuMs; }
    }
}

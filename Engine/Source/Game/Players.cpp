#include <Acheron/Game/Players.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::game
{
    using namespace world;
    using platform::Gamepad;
    using platform::InputState;

    void shareInput(const InputState& in, u32 count, std::span<InputState> out)
    {
        count = (std::min)({ count, 4u, static_cast<u32>(out.size()) });
        if (count == 0) return;
        const Gamepad* pads[4]{};
        u32 there = 0;
        for (u32 i = 0; i < 4; ++i) if (const Gamepad& p = i == 0 ? in.pad : in.morePads[i - 1]; p.connected || p.released) pads[there++] = &p;
        InputState bare;  // without anything
        bare.map = in.map;
        bare.mouseX = bare.mouseY = -1.0e4f;
        if (count == 1) { out[0] = in; if (there) out[0].pad = *pads[0]; out[0].morePads = {}; out[0].players = nullptr; return; }

        const bool each = there >= count;
        const u32 second = !each && there + 1 < count ? there + 1 : count;  // the player with the other half of the keyboard
        for (u32 i = 0; i < count; ++i)
        {
            InputState& o = out[i];
            const bool usedPad = o.usingPad;
            if (i == 0) { o = in; o.pad = each ? *pads[0] : Gamepad{}; o.morePads = {}; o.players = nullptr; }
            else
            {
                o = bare;
                if (const u32 p = each ? i : i - 1; p < there && i != second) { o.pad = *pads[p]; o.usingPad = true; }
            }
            if (i == 0) o.usingPad = each && usedPad;
            if (i == 0) o.noteDevice();
        }
        if (second >= count) return;

        // Its keys do what the first key of the action does.
        struct Pair { const char* action; u32 way; i32 key; };
        static constexpr Pair kPairs[] = {
            { "Move", 0, VK_UP }, { "Move", 1, VK_DOWN }, { "Move", 2, VK_LEFT }, { "Move", 3, VK_RIGHT }, { "Jump", 0, VK_RETURN }, { "Interact", 0, VK_BACK }, { "Attack", 0, VK_DELETE },
            { "HeavyAttack", 0, VK_INSERT }, { "Dodge", 0, VK_HOME }, { "Sprint", 0, VK_END } };
        InputState &one = out[0], &two = out[second];
        for (const Pair& p : kPairs)
        {
            const usize from = static_cast<usize>(p.key);
            const platform::InputAction* a = in.actions().find(p.action);
            i32 to = 0;
            if (a) for (const std::string& k : a->keys[p.way]) if (const i32 c = platform::inputCode(k); c > 0 && c < 259) { to = c; break; }
            if (to > 0 && to < 256) { two.keyDown[to] = in.keyDown[from]; two.keyPressed[to] = in.keyPressed[from]; two.keyReleased[to] = in.keyReleased[from]; }
            else if (to >= 256) { two.mouseDown[to - 256] = in.keyDown[from]; two.mousePressed[to - 256] = in.keyPressed[from]; two.mouseReleased[to - 256] = in.keyReleased[from]; }
            one.keyDown[from] = one.keyPressed[from] = one.keyReleased[from] = false;
        }
        two.shift = two.keyDown[VK_SHIFT];
    }

    std::array<f32, 4> screenPart(u32 i, u32 n, bool stacked)
    {
        if (n <= 1) return { 0, 0, 1, 1 };
        if (n == 2) return stacked ? std::array{ 0.0f, 0.5f * static_cast<f32>(i), 1.0f, 0.5f } : std::array{ 0.5f * static_cast<f32>(i), 0.0f, 0.5f, 1.0f };
        if (n == 3) return i == 0 ? std::array{ 0.0f, 0.0f, 0.5f, 1.0f } : std::array{ 0.5f, 0.5f * static_cast<f32>(i - 1), 0.5f, 0.5f };
        return { 0.5f * static_cast<f32>(i % 2), 0.5f * static_cast<f32>(i / 2), 0.5f, 0.5f };
    }

    entity::Viewer viewerOf(const PlayerView& v)
    {
        if (v.flat) return { v.focus, v.camera.forward(), -1.0f };  // the camera itself is far behind
        return { v.camera.position, v.camera.forward(), std::cos((std::min)(v.camera.fovDegrees * 1.2f, 170.0f) * 0.5f * kDegToRad) };
    }

    void hearPlayers(audio::SpatialAudio& audio, std::span<const PlayerView> views)
    {
        std::array<audio::SpatialAudio::Ear, 3> ears;
        usize n = 0;
        for (usize i = 1; i < views.size() && n < 3; ++i)
        {
            const CameraView& c = views[i].camera;
            ears[n++] = { views[i].ear.toFloat(), c.forward(), Vec3::cross(c.forward(), { std::cos(c.yaw), 0.0f, -std::sin(c.yaw) }), views[i].entity };
        }
        audio.moreEars(std::span(ears).first(n));
    }

    SpriteEye eyeOf(const CameraView& c)
    {
        SpriteEye e{ c.position, c.forward(), { std::cos(c.yaw), 0.0f, -std::sin(c.yaw) }, c.fovDegrees <= kFlatLens + 0.5f };
        return e;
    }

    namespace
    {
        void startRig(CameraRigComponent& r, const TransformComponent& t)
        {
            r.run = {};
            r.run.placed = true;
            r.run.pitch  = r.pitchDegrees * kDegToRad;
            r.run.yaw    = r.yawDegrees * kDegToRad;
            if (r.kind == CameraRigKind::ThirdPerson || r.kind == CameraRigKind::FirstPerson)  // behind the player
            {
                const Vec3 f = t.rotation.rotate({ 0, 0, 1 });
                r.run.yaw += std::atan2(f.x, f.z);
                if (r.kind == CameraRigKind::FirstPerson) r.run.pitch = 0.0f;
            }
            r.run.at = t.position + DVec3{ 0, r.height, 0 };
        }
        Vec3 wayOf(f32 yaw, f32 pitch) { return { std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw) }; }
    }

    const InputState* Players::begin(Scene& scene, const InputState* in, f32 dt, bool mouse)
    {
        ecs::Registry& reg = scene.registry();
        std::array<ecs::EntityId, 4> now{};
        m_only = (std::min)(scene.localPlayer(), platform::kMostPlayers - 1);
        reg.each<CharacterControllerComponent, CameraRigComponent, TransformComponent>([&](ecs::EntityId e, const CharacterControllerComponent& cc, const CameraRigComponent&, const TransformComponent&) {
            if (!cc.enablePlayerInput) return;
            if (m_only >= 0) { if (cc.player == m_only && now[0] == ecs::kNullEntity) now[0] = e; }
            else if (cc.player >= 0 && cc.player < 4 && now[cc.player] == ecs::kNullEntity) now[cc.player] = e;
        });
        m_count = 0;
        m_turns = false;
        std::array<u32, 4> order{};
        for (u32 i = 0; i < 4; ++i)
        {
            if (now[i] != m_of[i].entity) { m_of[i].entity = now[i]; m_of[i].camera.reset(); }
            if (now[i] != ecs::kNullEntity) order[m_count++] = i;
        }
        if (m_count == 0) return in;
        m_first = order[0];
        if (in)
        {
            std::array<InputState, 4> shared;
            for (u32 i = 0; i < m_count; ++i) shared[i].usingPad = m_of[order[i]].input.usingPad;
            shareInput(*in, m_count, shared);
            for (u32 i = 0; i < m_count; ++i) m_of[order[i]].input = std::move(shared[i]);
        }
        m_inputs.of = {};
        for (u32 k = 0; k < m_count; ++k)
        {
            One& one = m_of[order[k]];
            const usize number = numberOf(order[k]);
            if (in) m_inputs.of[number] = &one.input;
            CameraRigComponent& r = reg.get<CameraRigComponent>(one.entity);
            CharacterControllerComponent& cc = reg.get<CharacterControllerComponent>(one.entity);
            if (!r.run.placed) startRig(r, reg.get<TransformComponent>(one.entity));
            const bool turns = r.looks && (r.kind == CameraRigKind::ThirdPerson || r.kind == CameraRigKind::FirstPerson);
            m_turns |= turns && k == 0;
            if (in && turns && !one.camera.overridden())
            {
                const platform::InputMap& map = in->actions();
                const Vec2 stick = map.value(one.input, "Look");
                const f32 up = map.invertY ? -1.0f : 1.0f;
                f32 x = stick.x * 3.0f * dt * map.padSpeed, y = stick.y * 2.0f * dt * map.padSpeed * up;
                if (mouse && k == 0) { x += in->rawDeltaX * 0.0025f * map.mouseSpeed; y -= in->rawDeltaY * 0.0025f * map.mouseSpeed * up; }
                r.run.yaw   = std::remainder(r.run.yaw + x, kTwoPi);
                r.run.pitch += y;
            }
            else if (!turns) { r.run.yaw = r.yawDegrees * kDegToRad; r.run.pitch = r.pitchDegrees * kDegToRad; }
            if (turns) r.run.pitch = std::clamp(r.run.pitch, (std::max)((std::min)(r.lowestPitch, r.highestPitch), -88.0f) * kDegToRad, (std::min)((std::max)(r.lowestPitch, r.highestPitch), 88.0f) * kDegToRad);
            if (in && r.zooms && k == 0 && in->wheel != 0.0f) r.run.zoom = std::clamp(r.run.zoom * std::pow(0.88f, in->wheel), 0.4f, 2.5f);
            const bool follows = r.bodyFollows || r.kind == CameraRigKind::FirstPerson;
            if (follows) { cc.facing = true; cc.faceYaw = r.run.yaw; if (cc.turnSpeedDegrees <= 0.0f && !cc.seated && !cc.rooted && cc.down <= 0.0f) reg.get<TransformComponent>(one.entity).rotation = Quat::fromAxisAngle({ 0, 1, 0 }, r.run.yaw); }
            // "Up" is into the picture, also when it is seen from above.
            m_inputs.forward[number] = Vec3{ std::sin(r.run.yaw), 0.0f, std::cos(r.run.yaw) } * std::cos(r.run.pitch) + Vec3{ 0, std::sin(r.run.pitch), 0 };
            if (std::abs(r.run.pitch) > 1.4f) m_inputs.forward[number] = { std::sin(r.run.yaw), 0.0f, std::cos(r.run.yaw) };
        }
        if (!in) return nullptr;
        if (m_count == 1 && m_first == 0)
        {
            m_all = m_of[0].input;  // the only one has everything
            m_inputs.of = {};
            m_inputs.of[numberOf(0)] = &m_of[0].input;
            m_all.players = &m_inputs;
            return &m_all;
        }
        m_all = *in;  // what belongs to nobody, a door for example, hears all of them
        for (const Gamepad& p : in->morePads) { m_all.pad.down |= p.down; m_all.pad.pressed |= p.pressed; m_all.pad.released |= p.released; m_all.pad.connected |= p.connected; }
        m_all.players = &m_inputs;
        return &m_all;
    }

    std::array<Felt, 4> Players::feel(Scene& scene, const InputState& in, const DVec3& eye, f32 dt)
    {
        std::array<Hands, 4> hands{};
        std::array<Felt, 4> felt{}, out{};
        std::array<const InputState*, 4> of{};
        u32 count = 0;
        for (const One& one : m_of)
            if (scene.isValid(one.entity)) { of[count] = &one.input; hands[count++] = { one.entity, scene.transform(one.entity).worldPosition }; }
        if (count == 0) { of[0] = &in; hands[count++] = { ecs::kNullEntity, eye }; }
        stepVibrations(scene, dt, std::span(hands).first(count), felt);
        for (u32 i = 0; i < count; ++i)
        {
            m_most.low  = (std::max)(m_most.low, felt[i].low);
            m_most.high = (std::max)(m_most.high, felt[i].high);
            if (of[i]->pad.connected && of[i]->usingPad && of[i]->pad.number < 4) out[of[i]->pad.number] = felt[i];
        }
        return out;
    }

    void Players::update(Scene& scene, f32 dt, f32 aspect, const CameraShot* shot)
    {
        ecs::Registry& reg = scene.registry();
        const u32 before = m_shown;
        m_views.clear();
        m_focuses.clear();
        struct At { u32 player; CameraRigComponent* r; const CharacterControllerComponent* cc; const TransformComponent* t; };
        std::vector<At> all;
        for (u32 i = 0; i < 4; ++i)
            if (const ecs::EntityId e = m_of[i].entity; scene.isValid(e) && reg.has<CameraRigComponent>(e) && reg.has<CharacterControllerComponent>(e))
                all.push_back({ i, &reg.get<CameraRigComponent>(e), &reg.get<CharacterControllerComponent>(e), &reg.get<TransformComponent>(e) });
        if (all.empty()) { m_shown = 0; m_count = 0; return; }
        const bool together = all[0].r->everybody && all.size() > 1;
        // While a cutscene or a camera of the scene shows something to everybody there is one picture.
        bool sceneCamera = false;
        reg.each<CameraComponent>([&](ecs::EntityId, const CameraComponent& c) { sceneCamera |= c.priority > 0 && c.player == 0; });
        const u32 shown = together || shot || sceneCamera ? 1u : static_cast<u32>(all.size());

        for (u32 k = 0; k < all.size(); ++k)
        {
            const At& a = all[k];
            CameraRigComponent& r = *a.r;
            const std::array<f32, 4> part = screenPart(k < shown ? k : 0, shown, all[0].r->stacked);
            const f32 wide = aspect * part[2] / part[3];
            const Vec3 way = wayOf(r.run.yaw, r.run.pitch), right{ std::cos(r.run.yaw), 0.0f, -std::sin(r.run.yaw) }, up = Vec3::cross(way, right);

            // ---- what it looks at ----
            DVec3 wanted = a.t->worldPosition + DVec3{ 0, r.height, 0 };
            f32 grow = 0.0f;  // m the picture has to hold
            if (together && k == 0)
            {
                Vec2 low{ 1e9f, 1e9f }, high{ -1e9f, -1e9f };
                for (const At& b : all)
                {
                    const Vec3 d = (b.t->worldPosition + DVec3{ 0, r.height, 0 } - wanted).toFloat();
                    const Vec2 p{ Vec3::dot(d, right), Vec3::dot(d, up) };
                    low = { (std::min)(low.x, p.x), (std::min)(low.y, p.y) }; high = { (std::max)(high.x, p.x), (std::max)(high.y, p.y) };
                }
                wanted += DVec3(right * ((low.x + high.x) * 0.5f) + up * ((low.y + high.y) * 0.5f));
                grow = (std::max)((high.x - low.x + 4.0f) / wide, high.y - low.y + 4.0f) * 1.1f;
            }
            const f32 quick = r.lookAhead > 0.0f ? r.lookAhead / (std::max)(a.cc->moveSpeed, 0.1f) : 0.0f;
            Vec3 ahead = Vec3{ a.cc->velocity.x, 0.0f, a.cc->velocity.z } * quick;
            if (const f32 l = ahead.length(); l > r.lookAhead) ahead = ahead * (r.lookAhead / l);
            r.run.ahead += (ahead - r.run.ahead) * (1.0f - std::exp(-2.5f * dt));

            const auto towards = [&](f32 seconds) { return seconds > 1e-3f ? 1.0f - std::exp(-dt / seconds) : 1.0f; };
            bool cut = false;
            if ((wanted - r.run.at).length() > (std::max)(30.0f, r.distance * 1.5f + r.flatHeight)) { r.run.at = wanted; cut = true; }  // put somewhere else
            if (r.kind == CameraRigKind::FirstPerson)
            {
                // At once along the ground; steps and stairs a little later.
                const f64 y = r.run.at.y + (wanted.y - r.run.at.y) * static_cast<f64>(towards(a.cc->grounded ? 0.05f : 0.0f));
                r.run.at = wanted;
                r.run.at.y = std::clamp(y, wanted.y - 0.5, wanted.y + 0.5);
            }
            else
            {
                Vec3 off = (wanted - r.run.at).toFloat();
                const f32 x = Vec3::dot(off, right), y = Vec3::dot(off, up);
                const auto beyond = [](f32 v, f32 free) { return v > free ? v - free : v < -free ? v + free : 0.0f; };
                off = off - right * (x - beyond(x, r.freeWidth * 0.5f)) - up * (y - beyond(y, r.freeHeight * 0.5f));
                r.run.at += DVec3(off * towards(r.lag));
            }

            // ---- from where ----
            DVec3 at = r.run.at + DVec3(r.run.ahead);
            const bool flat = r.flat && r.kind != CameraRigKind::FirstPerson;
            f32 distance = r.kind == CameraRigKind::FirstPerson ? 0.0f : r.distance * r.run.zoom, fov = r.fovDegrees;
            const f32 seen = flat ? (std::max)((std::max)(r.flatHeight, 0.05f) * r.run.zoom, grow) : 0.0f;
            if (flat) { fov = kFlatLens; distance = seen * 0.5f / std::tan(kFlatLens * 0.5f * kDegToRad); }
            else if (grow > 0.0f) distance = (std::max)(distance, grow * 0.5f / std::tan(fov * 0.5f * kDegToRad));
            if (r.limited)
            {
                const f32 h = flat ? seen * 0.5f : distance * std::tan(fov * 0.5f * kDegToRad), w = h * wide;
                for (i32 i = 0; i < 3; ++i)
                {
                    const f64 half = static_cast<f64>(std::abs(right[i]) * w + std::abs(up[i]) * h);
                    const f64 a0 = (std::min)(r.low[i], r.high[i]) + half, b0 = (std::max)(r.low[i], r.high[i]) - half;
                    at[i] = a0 > b0 ? (a0 + b0) * 0.5 : std::clamp(at[i], a0, b0);
                }
            }
            PlayerView v;
            v.player = static_cast<i32>(numberOf(a.player));
            v.entity = m_of[a.player].entity;
            v.focus  = at;
            DVec3 eye = at;
            if (r.shoulder != 0.0f && r.kind == CameraRigKind::ThirdPerson) eye += DVec3(right * r.shoulder);
            if (r.kind == CameraRigKind::ThirdPerson && r.collides && !flat)
            {
                physics::QueryFilter filter;
                filter.ignore = v.entity;
                filter.ignoreParts = true;
                filter.characters = false;
                physics::QueryShape ball;
                ball.radius = 0.18f;
                physics::RayHit hit;
                f32 room = distance;
                if (physics::SimPhysics::shapecast(scene, ball, eye, -way, distance, hit, filter)) room = (std::max)(hit.distance, 0.25f);
                const f32 share = room / (std::max)(distance, 1e-3f);
                r.run.near_ += (share - r.run.near_) * (share < r.run.near_ ? 1.0f : 1.0f - std::exp(-4.0f * dt));  // in at once, out slowly
                distance *= r.run.near_;
                eye -= DVec3(way * distance);
                f32 ground = 0.0f;
                Vec3 n{};
                if (groundFor(scene, eye, ground, n)) eye.y = (std::max)(eye.y, static_cast<f64>(ground) + 0.2);
            }
            else eye -= DVec3(way * distance);
            v.camera = { eye, r.run.yaw, r.run.pitch, fov, flat ? distance - seen : 0.0f };
            v.flat = flat;
            const CameraView own = v.camera;
            v.camera = m_of[a.player].camera.update(scene, own, dt, shot, static_cast<i32>(a.player) + 1);
            if (m_of[a.player].camera.overridden())
            {
                v.flat  = v.camera.fovDegrees <= kFlatLens + 0.5f;
                if (!v.flat) v.focus = v.camera.position;
            }
            v.ear = v.flat ? v.focus - DVec3(v.camera.forward() * (seen * 0.5f)) : v.camera.position;
            v.cut = cut || m_of[a.player].camera.cut() || before != shown;
            v.x = part[0]; v.y = part[1]; v.w = part[2]; v.h = part[3];
            if (k < shown) { m_views.push_back(v); m_focuses.push_back(v.focus); }
        }
        m_shown = shown;
    }

    // =================================================================================
    // Self-test
    // =================================================================================
    std::string checkPlayers()
    {
        // ---- who gets what ----
        InputState in;
        const auto hold = [&](i32 key) { in.keyDown[static_cast<usize>(key)] = in.keyPressed[static_cast<usize>(key)] = true; };
        hold('D'); hold(VK_LEFT); hold(VK_RETURN);
        std::array<InputState, 4> o;
        shareInput(in, 2, o);
        const auto move = [&](u32 i) { return o[i].actions().value(o[i], "Move"); };
        if (move(0).x != 1.0f || move(1).x != -1.0f || !o[1].named("Jump", true) || o[0].named("Jump", true) || o[0].down(VK_LEFT)) return std::format("two at one keyboard: {} {}", move(0).x, move(1).x);
        in.pad.connected = true;
        in.pad.leftX = 0.5f;
        shareInput(in, 2, o);
        if (move(0).x != 1.0f || move(1).x != 0.5f || o[1].named("Jump", true)) return std::format("keyboard and pad: {} {}", move(0).x, move(1).x);
        in.morePads[1].connected = true;
        in.morePads[1].leftY = -0.25f;
        shareInput(in, 2, o);
        if (move(1).y != -0.25f || o[0].pad.leftX != 0.5f || move(0).x != 1.0f) return std::format("a pad each: {} {}", move(1).y, o[0].pad.leftX);
        shareInput(in, 4, o);
        if (move(1).x != 0.5f || move(2).y != -0.25f || move(3).x != -1.0f) return std::format("four: {} {} {}", move(1).x, move(2).y, move(3).x);
        shareInput(in, 1, o);
        if (move(0).x != 1.0f) return "one alone";

        // ---- parts of the screen: nothing twice, nothing left out ----
        for (u32 n = 1; n <= 4; ++n)
            for (const bool stacked : { false, true })
            {
                f32 area = 0.0f;
                for (u32 i = 0; i < n; ++i)
                {
                    const auto p = screenPart(i, n, stacked);
                    area += p[2] * p[3];
                    for (u32 k = 0; k < i; ++k) { const auto q = screenPart(k, n, stacked); if (p[0] < q[0] + q[2] && q[0] < p[0] + p[2] && p[1] < q[1] + q[3] && q[1] < p[1] + p[3]) return std::format("pictures {} and {} of {} lie on each other", k, i, n); }
                }
                if (std::abs(area - 1.0f) > 1e-5f) return std::format("{} pictures fill {:.2f} of the screen", n, area);
            }

        // ---- cameras ----
        Scene scene;
        const auto person = [&](i32 player, const DVec3& at, CameraRigKind kind) {
            const ecs::EntityId e = scene.createEntity(std::format("Player {}", player));
            scene.transform(e).position = at;
            CharacterControllerComponent cc;
            cc.player = player;
            scene.registry().emplace<CharacterControllerComponent>(e, cc);
            CameraRigComponent r;
            r.kind = kind;
            r.lag  = 0.0f;
            scene.registry().emplace<CameraRigComponent>(e, r);
            return e;
        };
        const auto rig = [&](ecs::EntityId e) -> CameraRigComponent& { return scene.registry().get<CameraRigComponent>(e); };
        Players p;
        const InputState none;
        const auto frame = [&](const InputState& i) { const InputState* given = p.begin(scene, &i, 1.0f / 60.0f, true); scene.updateTransforms(); p.update(scene, 1.0f / 60.0f, 16.0f / 9.0f); return given; };
        if (p.begin(scene, &none, 0.016f, true) != &none || p.active()) return "a scene without players has some";
        const ecs::EntityId a = person(0, { 10, 0, 0 }, CameraRigKind::SideView);
        rig(a).flat = true; rig(a).flatHeight = 10.0f; rig(a).pitchDegrees = 0.0f;
        (void)frame(none);
        if (p.views().size() != 1) return "one player, not one picture";
        {
            // Flat: 5 m above the middle is the upper edge of the picture.
            const PlayerView& v = p.views()[0];
            const Vec3 d = (v.focus + DVec3{ 0, 5, 0 } - v.camera.position).toFloat();
            const f32 y = d.y / d.z / std::tan(v.camera.fovDegrees * 0.5f * kDegToRad);
            if (std::abs(y - 1.0f) > 1e-3f || std::abs(v.focus.x - 10.0) > 1e-6 || std::abs(v.focus.y - 1.5) > 1e-6 || !v.flat) return std::format("a flat picture: its edge is at {:.4f}, it looks at {:.2f}, {:.2f}", y, v.focus.x, v.focus.y);
        }
        // It lets the player walk in the middle, then follows; and it does not leave its limits.
        rig(a).freeWidth = 4.0f;
        scene.transform(a).position.x = 11.5;
        (void)frame(none);
        if (std::abs(p.views()[0].focus.x - 10.0) > 1e-4) return "the free width of a camera";
        scene.transform(a).position.x = 15.0;
        (void)frame(none);
        if (std::abs(p.views()[0].focus.x - 13.0) > 1e-4) return std::format("beyond the free width: {:.3f}", p.views()[0].focus.x);
        rig(a).limited = true; rig(a).low = { -100, -1, -100 }; rig(a).high = { 20, 100, 100 };
        (void)frame(none);
        if (std::abs(p.views()[0].focus.x - (20.0 - 5.0 * 16.0 / 9.0)) > 1e-3 || std::abs(p.views()[0].focus.y - 4.0) > 1e-3) return std::format("limits: {:.3f} {:.3f}", p.views()[0].focus.x, p.views()[0].focus.y);
        rig(a).limited = false; rig(a).freeWidth = 0.0f;

        // Two: each its half, each its keys; together: one picture that holds both.
        const ecs::EntityId b = person(1, { 40, 0, 0 }, CameraRigKind::ThirdPerson);
        InputState keys;
        keys.keyDown['A'] = keys.keyDown[VK_RIGHT] = true;
        const InputState* given = frame(keys);
        if (p.views().size() != 2 || p.views()[1].x != 0.5f || p.views()[0].w != 0.5f) return "two players do not share the screen";
        if (!given || !given->of(0) || !given->of(1) || given->of(2) || given->actions().value(*given->of(0), "Move").x != -1.0f || given->actions().value(*given->of(1), "Move").x != 1.0f) return "two players do not have their own keys";
        rig(a).everybody = true;
        for (u32 i = 0; i < 4; ++i) (void)frame(none);
        if (p.views().size() != 1) return "everybody in one picture: there are more";
        for (const ecs::EntityId e : { a, b })
        {
            const PlayerView& v = p.views()[0];
            const Vec3 d = (scene.transform(e).position + DVec3{ 0, 1.5, 0 } - v.camera.position).toFloat();
            if (std::abs(d.x / d.z) > std::tan(v.camera.fovDegrees * 0.5f * kDegToRad) * 16.0f / 9.0f) return "everybody in one picture: one is outside";
        }
        rig(a).everybody = false;

        // The mouse turns the third person camera, only so far up; the body follows if it should.
        rig(a).kind = CameraRigKind::ThirdPerson; rig(a).flat = false; rig(a).bodyFollows = true;
        InputState m;
        m.rawDeltaX = 100.0f; m.rawDeltaY = -5000.0f;
        const f32 yaw = rig(a).run.yaw;
        (void)frame(m);
        if (std::abs(rig(a).run.yaw - yaw - 0.25f) > 1e-3f || std::abs(rig(a).run.pitch - rig(a).highestPitch * kDegToRad) > 1e-3f) return std::format("looking around: {:.3f} {:.3f}", rig(a).run.yaw - yaw, rig(a).run.pitch);
        if (const Vec3 f = scene.transform(a).rotation.rotate({ 0, 0, 1 }); std::abs(std::remainder(std::atan2(f.x, f.z) - rig(a).run.yaw, kTwoPi)) > 1e-3f) return "the body does not follow the camera";
        // A camera of the scene for one of them.
        const ecs::EntityId c = scene.createEntity("Camera");
        scene.transform(c).position = { 0, 50, 0 };
        CameraComponent cam;
        cam.priority = 5; cam.player = 2; cam.blendSeconds = 0.0f;
        scene.registry().emplace<CameraComponent>(c, cam);
        (void)frame(none);
        if (p.views().size() != 2 || p.views()[0].camera.position.y > 40.0 || std::abs(p.views()[1].camera.position.y - 50.0) > 1e-3) return "a camera for the second player";
        scene.registry().get<CameraComponent>(c).player = 0;
        (void)frame(none);
        if (p.views().size() != 1 || std::abs(p.views()[0].camera.position.y - 50.0) > 1e-3) return "a camera for all";

        // ---- T26.13: who feels what ----
        InputState pads;
        pads.pad.connected = pads.morePads[2].connected = true;
        pads.morePads[2].number = 3;
        pads.pad.leftX = pads.morePads[2].leftX = 1.0f;
        (void)frame(pads);
        const auto second = std::ranges::find_if(p.views(), [](const PlayerView& v) { return v.player == 0; });
        vibrate(scene, { .low = 0.6f, .of = second != p.views().end() ? second->entity : ecs::kNullEntity });
        vibrate(scene, { .high = 0.4f });
        const std::array<Felt, 4> felt = p.feel(scene, pads, {}, 0.0f);
        if (std::abs(felt[0].low - 0.6f) > 1e-3f || felt[3].low != 0.0f || std::abs(felt[3].high - 0.4f) > 1e-3f || std::abs(felt[0].high - 0.4f) > 1e-3f || felt[1].high != 0.0f)
            return std::format("the pads feel {:.2f} {:.2f} | {:.2f} {:.2f}, the second {:.2f}", felt[0].low, felt[0].high, felt[3].low, felt[3].high, felt[1].high);
        scene.vibrations().clear();
        return {};
    }
}

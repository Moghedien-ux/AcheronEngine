// T21.5: the predefined classes of Content/Classes/Library, played with physics but without a window.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/World/FollowCamera.h>
#include <Acheron/World/GameCamera.h>
#include <algorithm>
#include <format>
#include <chrono>
#include <cmath>
#include <filesystem>

namespace acheron::script
{
    using ecs::EntityId;
    using namespace world;

    // T25.2: a player gets into a car, a boat and a glider with the keys, drives, and gets out.
    static std::string checkVehicleClasses(content::AssetDatabase& assets)
    {
        entity::ClassLibrary& lib = assets.classLibrary();
        const auto classOf = [&](const char* name) { return assets.resolve(std::string("Content/Classes/Library/") + name + ".achclass", reflect::AssetKind::Class); };
        std::string said;
        for (const char* kind : { "Car", "Boat", "Glider" })
        {
            const bool boat = kind[0] == 'B', glider = kind[0] == 'G';
            Scene s;
            s.setMeshes([&](u64 id) { return assets.mesh(id); });
            entity::EntityRuntime rt;
            physics::SimPhysics p;
            GameCamera view;
            const EntityId floor = s.createEntity("Floor");
            s.transform(floor).position.y = boat ? -8.5 : -0.5;
            s.registry().emplace<ColliderComponent>(floor).halfExtents = { 200, 0.5f, 3000 };
            if (boat)
            {
                LakeComponent& l = s.registry().emplace<LakeComponent>(s.createEntity("Lake"));
                l.radius = 480; l.level = 0; l.depth = 8;
                const EntityId pier = s.createEntity("Pier");
                s.transform(pier).position = { -3.0, -0.2, 0 };
                s.registry().emplace<ColliderComponent>(pier).halfExtents = { 1.6f, 0.5f, 3 };
            }
            const EntityId thing = lib.spawn(s, classOf(kind), { 0, 0, 0 }), player = lib.spawn(s, classOf("Player"), { -2.0, boat ? 0.35 : 0.02, 0 }, Quat::fromEulerDegrees({ 0, 90, 0 }));
            if (!s.isValid(thing) || !s.isValid(player)) return "a class cannot be made";
            rt.begin(s, assets);
            platform::InputState in;
            f32 most = 0.0f, high = 0.0f, fov = 0.0f;
            CameraView seen{};
            const auto run = [&](f32 seconds, const char* keys, const char* once = "") {
                for (i32 i = 0; i < static_cast<i32>(std::lround(seconds * 60.0f)); ++i)
                {
                    in.keyDown.fill(false);
                    in.keyPressed.fill(false);
                    for (const char* k = keys; *k; ++k) in.keyDown[static_cast<u8>(*k)] = true;
                    if (i == 0) for (const char* k = once; *k; ++k) in.keyDown[static_cast<u8>(*k)] = in.keyPressed[static_cast<u8>(*k)] = true;
                    s.tick(1.0f / 60.0f);
                    p.step(s, 1.0f / 60.0f, &in, { 0, 0, 1 });
                    rt.tick(1.0f / 60.0f, {}, &in);
                    updateFollowCameras(s, 1.0f / 60.0f, &in);
                    s.updateTransforms();
                    seen = view.update(s, { { 0, 2, -5 }, 0, 0, 60 }, 1.0f / 60.0f);
                    fov  = (std::max)(fov, seen.fovDegrees);
                    most = (std::max)(most, s.registry().get<VehicleComponent>(thing).speed);
                    high = (std::max)(high, static_cast<f32>(s.transform(thing).position.y));
                }
            };
            const auto& cc = s.registry().get<CharacterControllerComponent>(player);
            const VehicleComponent& v = s.registry().get<VehicleComponent>(thing);
            run(1.0f, "");
            const f32 rests = static_cast<f32>(s.transform(thing).position.y);
            run(0.5f, "", "E");
            if (!cc.seated || !v.player) return std::format("{}: nobody gets in (focus {}, {:.1f} m away, driver {}, ride {}, seated {})", kind, scriptVariable(rt, player, "focus") ? scriptVariable(rt, player, "focus")->toString() : "?", (s.transform(player).worldPosition - s.transform(thing).position).length(), scriptVariable(rt, thing, "driver") ? scriptVariable(rt, thing, "driver")->toString() : "?", scriptVariable(rt, player, "ride") ? scriptVariable(rt, player, "ride")->toString() : "?", cc.seated);
            if (glider) { run(14.0f, "\x10"); run(6.0f, "S"); }  // throttle; then the stick back
            else run(6.0f, "W");
            const DVec3 to = s.transform(thing).position - s.transform(player).worldPosition;
            const f32 behind = static_cast<f32>((seen.position - s.transform(thing).position).length());
            if (to.length() > 3.0) return std::format("{}: the driver stays behind", kind);
            if (behind < 3.0f || behind > 16.0f || !view.overridden()) return std::format("{}: the camera is {:.1f} m away", kind, behind);
            const f32 yawBefore = std::atan2(s.transform(thing).rotation.rotate({ 0, 0, 1 }).x, s.transform(thing).rotation.rotate({ 0, 0, 1 }).z);
            if (glider) { run(0.8f, "D"); run(3.0f, "S"); }
            else run(1.5f, "WD");
            const Vec3 now = s.transform(thing).rotation.rotate({ 0, 0, 1 });
            const f32 turned = std::remainder(std::atan2(now.x, now.z) - yawBefore, kTwoPi), up = s.transform(thing).rotation.rotate({ 0, 1, 0 }).y;
            said += std::format("{}{} at rest {:.2f} m, {:.1f} m/s, {:.1f} m high, turned {:.0f} degrees, {:.2f} upright", said.empty() ? "" : "; ", kind, rests, most, high, turned * kRadToDeg, up);
            if (std::abs(rests) > 0.12f || most < (glider ? 25.0f : boat ? 6.0f : 15.0f) || turned < 0.1f || (glider ? high < 15.0f : up < 0.9f || high > 0.6f)) return std::format("{}", said);
            if (!glider) run(4.0f, "S");
            run(1.5f, "", "E");
            if (cc.seated || v.player || s.isValid(s.parentOf(player)) || view.overridden()) return std::format("{}: nobody gets out", kind);
            rt.end();
        }
        ACH_LOG_INFO("Script", "Vehicles: {}", said);
        return {};
    }

    void checkLibrary(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check)
    {
        const std::string folder = "Content/Classes/Library/";
        std::error_code ec;
        if (!std::filesystem::exists(assets.contentRoot() + folder, ec)) { ACH_LOG_WARN("Script", "No class library in '{}': its tests are left out.", assets.contentRoot() + folder); return; }
        entity::ClassLibrary& lib = assets.classLibrary();
        const auto classOf = [&](const std::string& name) { return assets.resolve(folder + name + ".achclass", reflect::AssetKind::Class); };
        bool allFine = true;
        for (const auto& f : std::filesystem::directory_iterator(assets.contentRoot() + folder, ec))
        {
            if (f.path().extension() != ".achclass") continue;
            const auto cls = lib.find(classOf(f.path().stem().string()));
            std::string error;
            if (!cls) error = "cannot be used";
            else (void)compileClass(assets, *cls, error);
            if (!error.empty()) { allFine = false; ACH_LOG_WARN("Script", "{}: {}", f.path().stem().string(), error); }
        }
        check(allFine, "T21.5: every class of the library compiles");
        if (!allFine) return;

        Scene scene;
        entity::EntityRuntime rt;
        physics::SimPhysics physics;
        const auto make = [&](const char* cls, const DVec3& at) { return lib.spawn(scene, classOf(cls), at); };
        const auto prop = [&]<typename T>(EntityId e, const char* name, T v) {
            T* p = scene.registry().get<entity::ClassInstanceComponent>(e).values.find<T>(name);
            if (p) *p = std::move(v);
            else check(false, name);
        };
        const auto value = [&](EntityId e, std::string_view name) { const Value* v = scriptVariable(rt, e, name); return v ? v->toString() : std::string("?"); };
        const auto ref = [&](EntityId e) { return reflect::EntityRef{ scene.uuid(e) }; };

        const EntityId player = make("Player", {}), door = make("Door", { 0, 0, 3 }), coin = make("Pickup", { 6, 0, 0 }), lift = make("MovingPlatform", { 20, 0.15, 0 }), lever = make("Lever", { -6, 0, 0 });
        const EntityId other = make("Door", { -10, 0, 0 }), zone = make("CameraZone", { 0, 0, -20 }), save = make("Checkpoint", { 30, 0, 30 }), spawner = make("Spawner", { 0, 0, 60 });
        const EntityId crate = make("Destructible", { 40, 0.5, 0 }), gun = make("Weapon", { 40, 0.5, -10 }), chest = make("Chest", { 60, 0, 0 }), lamp = make("LightZone", { -40, 0, 0 }), told = make("FactZone", { -40, 0, 0 });
        const EntityId floor = scene.createEntity("Floor");
        scene.transform(floor).position.y = -0.5;
        scene.registry().emplace<ColliderComponent>(floor).halfExtents = { 200.0f, 0.5f, 200.0f };
        const EntityId npc = make("Npc", { -60, 0, 0 });
        prop(door, "key", std::string("Key"));
        prop(coin, "item", std::string("Key"));
        prop(lever, "targets", std::vector<reflect::EntityRef>{ ref(other) });
        prop(spawner, "what", reflect::AssetRef{ classOf("Pickup") });
        prop(spawner, "interval", 0.1f);
        prop(chest, "contents", reflect::AssetRef{ classOf("Pickup") });
        scene.updateTransforms();
        rt.begin(scene, assets);
        const auto run = [&](f32 seconds) {
            for (i32 i = 0; i < static_cast<i32>(std::lround(seconds * 60.0f)); ++i)
            {
                physics.step(scene, 1.0f / 60.0f);
                for (const auto& ev : physics.collisions()) rt.collided(ev.entityA, ev.entityB, ev.impactSpeed);
                for (const auto& ev : physics.overlaps()) rt.overlapped(ev.trigger, ev.other, ev.entered);
                rt.tick(1.0f / 60.0f, {});
                scene.updateTransforms();
            }
        };
        const auto walk = [&](EntityId e, const DVec3& to) { scene.transform(e).position = to; scene.updateTransforms(); };
        const auto send = [&](EntityId to, const char* what) { rt.send(player, to, rt.declareMessage(what), { ref(player) }); };
        const auto angle = [&](EntityId e) { return scene.transform(scene.childrenOf(e)[0]).rotation.toEulerDegrees().y; };
        const auto instances = [&](const char* cls) { u32 n = 0; scene.registry().each<entity::ClassInstanceComponent>([&](EntityId, const entity::ClassInstanceComponent& i) { n += i.cls.id == classOf(cls); }); return n; };

        // ---- physics ----
        physics::RayHit hit{};
        const bool panel = physics::SimPhysics::raycast(scene, { 0.5f, 1.0f, 0.0f }, { 0, 0, 1 }, 10.0f, hit, player, true) && std::abs(hit.distance - 2.97f) < 0.01f;
        const bool through = !physics::SimPhysics::raycast(scene, { 0.0f, 1.0f, -30.0f }, { 0, 0, 1 }, 20.0f, hit);
        check(panel && through, "T21.5: colliders of parts are where the parts are, rays pass trigger volumes");

        // ---- damage(amount, from, point) of any weapon breaks what is Breakable, without a class (T25.9) ----
        {
            const EntityId wall = scene.createEntity("Breakable Wall");
            scene.transform(wall).position = { 100, 1.5, 0 };
            scene.transform(wall).scale = { 4, 3, 0.3f };
            scene.registry().emplace<MeshRendererComponent>(wall).mesh.id = assets.resolve("builtin://mesh/cube", reflect::AssetKind::Mesh);
            scene.registry().emplace<ColliderComponent>(wall);
            scene.registry().emplace<BreakableComponent>(wall).strength = 10.0f;
            JobSystem workers{ 2 };
            Breakables breaks;
            u32 off = 0;
            const auto frames = [&](u32 n) { for (u32 i = 0; i < n; ++i) { rt.tick(1.0f / 60.0f, {}); breaks.update(scene, assets, workers, {}, 1.0f / 60.0f, true, true); for (const BreakEvent& b : breaks.events()) off += b.pieces; rt.broke(breaks.events()); scene.updateTransforms(); } };
            const auto blow = [&](EntityId to, f32 amount, const Vec3& at = { 100.0f, 1.5f, -0.15f }) { rt.send(player, to, rt.declareMessage("damage"), { amount, ref(player), at }); };
            frames(2);
            blow(wall, 4.0f);
            frames(2);
            const u32 weak = off;
            blow(wall, 40.0f);
            frames(2);
            const u32 strong = off;
            const f32 share = brokenShare(scene, wall);
            const std::vector<EntityId> pieces = scene.childrenOf(wall);
            if (!pieces.empty()) blow(pieces.back(), 60.0f, scene.transform(pieces.back()).worldPosition.toFloat());  // a ray hits a piece, not the wall
            frames(2);
            check(weak == 0 && strong > 0 && share > 0.0f && share < 1.0f && off > strong, std::format("T25.9: damage messages break things: {} pieces, then {}, then {}, {:.0f} %", weak, strong, off, share * 100.0f).c_str());
            scene.destroyEntity(wall);
        }

        // ---- a stack of crates ----
        {
            Scene s;
            physics::SimPhysics p;
            const EntityId ground = s.createEntity("Ground");
            s.transform(ground).position.y = -0.5;
            s.registry().emplace<ColliderComponent>(ground).halfExtents = { 50.0f, 0.5f, 50.0f };
            EntityId crates[6];
            for (u32 i = 0; i < 6; ++i)
            {
                crates[i] = s.createEntity("Crate");
                s.transform(crates[i]).position = { 0.05 * (i % 2), 0.52 + 1.01 * i, 0.04 * (i % 3) };
                s.registry().emplace<ColliderComponent>(crates[i]);
                s.registry().emplace<RigidBodyComponent>(crates[i]).mass = 20.0f;
            }
            s.updateTransforms();
            for (u32 i = 0; i < 600; ++i) p.step(s, 1.0f / 60.0f);
            f32 moved = 0.0f, tilt = 0.0f, sunk = 0.0f;
            u32 asleep = 0;
            for (u32 i = 0; i < 6; ++i)
            {
                const TransformComponent& t = s.transform(crates[i]);
                moved = (std::max)(moved, std::abs(static_cast<f32>(t.position.x) - 0.05f * static_cast<f32>(i % 2)));
                tilt  = (std::max)(tilt, 1.0f - t.rotation.rotate({ 0, 1, 0 }).y);
                sunk  = (std::max)(sunk, std::abs(static_cast<f32>(t.position.y) - 0.5f - static_cast<f32>(i)));
                asleep += s.registry().get<RigidBodyComponent>(crates[i]).sleeping;
            }
            if (moved > 0.05f || tilt > 0.001f || sunk > 0.06f || asleep != 6) ACH_LOG_WARN("Script", "Stack: moved {:.3f}, tilt {:.4f}, sunk {:.3f}, {} asleep", moved, tilt, sunk, asleep);
            s.destroyEntity(crates[0]);  // what they stood on is gone
            for (u32 i = 0; i < 300; ++i) p.step(s, 1.0f / 60.0f);
            const f64 second = s.transform(crates[1]).position.y;
            if (std::abs(second - 0.5) > 0.1) ACH_LOG_WARN("Script", "Stack: the second crate is at {:.3f}", second);
            check(std::abs(second - 0.5) <= 0.1, "T21.5: sleeping crates fall when the lowest one is taken away");
            check(moved <= 0.05f && tilt <= 0.001f && sunk <= 0.06f && asleep == 6, "T21.5: six crates on top of each other stand still");
        }

        // ---- what it costs: 125 stacks of 4 crates and 1,000 colliders that never move (a number for the log, not a check) ----
        {
            Scene s;
            physics::SimPhysics p;
            for (u32 i = 0; i < 1000; ++i)
            {
                const EntityId tile = s.createEntity("Tile");
                s.transform(tile).position = { 4.0 * (i % 40), -0.5, 4.0 * (i / 40) };
                s.registry().emplace<ColliderComponent>(tile).halfExtents = { 2.0f, 0.5f, 2.0f };
            }
            for (u32 i = 0; i < 500; ++i)
            {
                const EntityId box = s.createEntity("Crate");
                s.transform(box).position = { 3.0 * (i / 4 % 25), 0.52 + 1.01 * (i % 4), 3.0 * (i / 100) };
                s.registry().emplace<ColliderComponent>(box);
                s.registry().emplace<RigidBodyComponent>(box).mass = 20.0f;
            }
            s.updateTransforms();
            const auto time = [&](u32 steps) {
                const auto t = std::chrono::steady_clock::now();
                for (u32 i = 0; i < steps; ++i) p.step(s, 1.0f / 60.0f);
                return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t).count() / steps;
            };
            const f64 falling = time(30);
            const u32 contacts = p.stats().contacts;
            (void)time(150);
            const f64 asleep = time(30);
            ACH_LOG_INFO("Physics", "500 crates on 1,000 tiles: {:.2f} ms a step while they settle ({} contact points), {:.2f} ms with {} still awake", falling, contacts, asleep, p.stats().activeBodies);
            check(p.stats().activeBodies == 0, "T21.5: 125 stacks fall asleep and stay asleep");
        }

        // ---- things to use ----
        send(door, "interact");
        run(1.0f);
        const bool locked = angle(door) == 0.0f;
        walk(player, { 6, 0, 0 });
        run(0.2f);
        const bool taken = !scene.isValid(coin) && value(player, "items") == "[Key]";
        walk(player, { 0, 0, 1.5 });
        run(0.3f);
        const bool focus = value(player, "focus") != "nil";
        send(door, "interact");
        run(1.0f);
        check(locked && taken && focus && std::abs(angle(door) - 90.0f) < 0.01f, "T21.5: a pickup is collected and opens the locked door; the player sees what it can use");
        send(lever, "interact");
        run(1.5f);
        check(std::abs(angle(other) - 90.0f) < 0.01f, "T21.5: a lever opens a door elsewhere");
        send(chest, "interact");
        run(1.0f);
        check(instances("Pickup") >= 1 + 3 && value(spawner, "made") == "3", "T21.5: spawner and chest make instances");

        // ---- the platform takes the player along ----
        walk(player, scene.transform(lift).position + DVec3(Vec3{ 0.5f, 0.15f, 0.5f }));
        run(0.1f);
        f32 off = 0.0f, top = 0.0f;
        for (u32 i = 0; i < 100; ++i)
        {
            run(0.1f);
            off = (std::max)(off, std::abs(static_cast<f32>(scene.transform(player).position.y - scene.transform(lift).position.y) - 0.15f));
            top = (std::max)(top, static_cast<f32>(scene.transform(player).position.y));
        }
        check(off < 0.06f && top > 3.0f && std::abs(scene.transform(player).position.x - 20.5) < 0.05, "T21.5: a lift carries the player");

        // ---- zones ----
        GameCamera view;
        const CameraView own{ { 1, 2, 3 }, 0.0f, 0.0f, 60.0f };
        (void)view.update(scene, own, 0.1f);
        walk(player, { 0, 0, -20 });
        run(0.1f);
        const CameraView first = view.update(scene, own, 0.05f);
        for (u32 i = 0; i < 30; ++i) (void)view.update(scene, own, 0.1f);
        const CameraView there = view.update(scene, own, 0.1f);
        const EntityId eye = scene.childrenOf(zone)[0];
        const Vec3 at = (scene.transform(player).position + DVec3(Vec3{ 0, 1.2f, 0 }) - there.position).toFloat().normalized();
        const bool shown = view.overridden() && (first.position - own.position).toFloat().length() < 1.0f && (there.position - scene.transform(eye).worldPosition).toFloat().length() < 0.01f && Vec3::dot(at, there.forward()) > 0.999f;
        walk(player, { 30, 0, 30 });
        run(0.1f);
        for (u32 i = 0; i < 30; ++i) (void)view.update(scene, own, 0.1f);
        check(shown && !view.overridden(), "T21.5: a camera zone takes the view, follows the player and gives it back");
        walk(player, { 30, -60, 30 });
        send(player, "respawn");
        run(0.1f);
        check((scene.transform(player).position - scene.transform(save).position).toFloat().length() < 0.1f, "T21.5: respawn at the last checkpoint");
        prop(told, "fact", std::string("near"));  // T25.6
        const auto isNear = [&] { const game::FactValue* f = rt.facts.find("near"); return f && *f == game::FactValue(true); };
        walk(player, { -40, 0, 0 });
        run(1.2f);
        const bool near1 = isNear();
        const f32 bright = scene.registry().get<LightComponent>(scene.childrenOf(lamp)[0]).intensity;
        walk(player, { 0, 0, 1.5 });
        run(1.2f);
        check(bright == 40.0f && scene.registry().get<LightComponent>(scene.childrenOf(lamp)[0]).intensity == 0.0f, "T21.5: a light zone fades in and out");
        check(near1 && !isNear(), "T25.6: a fact zone says whether somebody is in it");

        // ---- shooting ----
        rt.send(player, gun, rt.declareMessage("activate"), { true });
        run(3.0f);
        rt.send(player, gun, rt.declareMessage("activate"), { false });
        check(!scene.isValid(crate) && instances("Debris") == 10, "T21.5: a weapon shoots a crate to pieces");
        run(12.0f);
        check(instances("Debris") == 0 && instances("Projectile") == 0, "T21.5: pieces and shots clean up after themselves");

        // ---- characters ----
        const DVec3 home{ -60, 0, 0 };
        f32 strayed = 0.0f, walked = 0.0f;
        for (u32 i = 0; i < 150; ++i)
        {
            const DVec3 was = scene.transform(npc).position;
            run(0.1f);
            walked += (scene.transform(npc).position - was).toFloat().length();
            strayed = (std::max)(strayed, (scene.transform(npc).position - home).toFloat().length());
        }
        check(walked > 2.0f && strayed < 7.5f, "T21.5: an Npc strolls around its place");
        const EntityId beast = make("Creature", { 0, 0, 14 });
        run(6.0f);
        const f32 gap = (scene.transform(beast).position - scene.transform(player).position).toFloat().length();
        check(gap > 2.5f && gap < 6.0f, "T21.5: a creature follows the player and keeps its distance");
        rt.end();
        const std::string fault = checkVehicleClasses(assets);
        check(fault.empty(), fault.empty() ? "T25.2: a player drives a car, a boat and a glider" : ("T25.2: vehicle classes: " + fault).c_str());
    }
}

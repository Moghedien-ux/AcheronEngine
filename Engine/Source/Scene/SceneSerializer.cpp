#include <Acheron/Scene/SceneSerializer.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_map>

namespace acheron
{
    namespace
    {
        std::string escapeStr(const std::string& s)
        {
            std::string out;
            out.reserve(s.size());
            for (char c : s) out.push_back((c == '\n' || c == '\r') ? ' ' : c);
            return out;
        }
    }

    std::string SceneSerializer::serializeToString(const Scene& scene, const AssetManager& assets)
    {
        std::ostringstream out;
        out << std::fixed << std::setprecision(5);
        out << "ACHERON_SCENE 2\n";
        out << "SCENE_NAME " << escapeStr(scene.name()) << "\n";
        out << "DIRECTIVE " << scene.directiveClassName() << " ";
        if (const auto* dir = scene.directive())
            out << ClassRegistry::instance().serializeProperties(*dir);
        out << "\n";

        const auto& env = scene.environment();
        out << "ENV_SUN " << env.sunAzimuthDeg << " " << env.sunElevationDeg << " "
            << env.sunColor.x << " " << env.sunColor.y << " " << env.sunColor.z << " " << env.sunIntensity << "\n";
        out << "ENV_SKY " << env.skyZenith.x << " " << env.skyZenith.y << " " << env.skyZenith.z << " "
            << env.skyHorizon.x << " " << env.skyHorizon.y << " " << env.skyHorizon.z << " "
            << env.groundBounce.x << " " << env.groundBounce.y << " " << env.groundBounce.z << " "
            << env.ambientIblStrength << "\n";
        out << "ENV_FOG " << env.fogStart << " " << env.fogDensity << "\n";
        out << "ENV_SHADOW " << (env.shadowsEnabled ? 1 : 0) << " " << env.shadowStrength << " "
            << env.shadowBias << " " << env.shadowNormalBias << " " << env.shadowOrthoHalfSize << "\n";
        out << "ENV_PHYSICS " << env.gravity.x << " " << env.gravity.y << " " << env.gravity.z << " "
            << (env.groundPlaneEnabled ? 1 : 0) << " " << env.groundPlaneY << "\n";
        out << "ENV_WORLD " << env.cloudCoverage << " " << env.cloudSpeed << " "
            << env.windStrength << " " << env.waterLevel << "\n";
        out << "ENV_WORLD_V11 " << env.cloudType << " " << env.cloudAltitude << " "
            << env.cloudThickness << " " << env.cloudShadowStrength << " "
            << env.aerialPerspectiveStrength << " "
            << env.windDirectionXZ.x << " " << env.windDirectionXZ.y << " "
            << env.oceanWaveAmplitude << " " << env.oceanWaveChoppiness << " "
            << env.oceanFoamStrength << "\n";

        const auto& reg  = scene.registry();
        const auto& ents = reg.entities();

        std::unordered_map<u64, i32> idMap;
        for (usize i = 0; i < ents.size(); ++i) idMap[ents[i].pack()] = static_cast<i32>(i);

        for (usize i = 0; i < ents.size(); ++i)
        {
            const auto e = ents[i];
            out << "ENTITY " << i << "\n";

            if (const auto* tag = reg.tryGet<ecs::TagComponent>(e))
            {
                out << "  TAG " << (tag->active ? 1 : 0) << " " << escapeStr(tag->name) << "\n";
            }
            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(e))
            {
                const i32 parentIdx = (tr->parent.isValid() && idMap.contains(tr->parent.pack())) ? idMap[tr->parent.pack()] : -1;
                out << "  TRANSFORM "
                    << tr->position.x << " " << tr->position.y << " " << tr->position.z << " "
                    << tr->rotation.x << " " << tr->rotation.y << " " << tr->rotation.z << " " << tr->rotation.w << " "
                    << tr->scale.x << " " << tr->scale.y << " " << tr->scale.z << " "
                    << parentIdx << "\n";
            }
            if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
            {
                const auto* mat = assets.getMaterial(mr->material);
                out << "  MESH " << (mr->visible ? 1 : 0) << " " << (mr->castShadows ? 1 : 0) << " "
                    << (mr->wireframe ? 1 : 0) << " "
                    << mr->colorTint.x << " " << mr->colorTint.y << " " << mr->colorTint.z << " " << mr->colorTint.w << " "
                    << (mr->meshName.empty() ? "Cube" : mr->meshName) << " "
                    << (mat ? mat->name : (mr->materialName.empty() ? "StudioGrid" : mr->materialName)) << " "
                    << (mr->useMeshSubmeshMaterials ? 1 : 0) << "\n";
            }
            if (const auto* anim = reg.tryGet<ecs::AnimatorComponent>(e))
            {
                out << "  ANIMATOR " << (anim->playing ? 1 : 0) << " " << (anim->looping ? 1 : 0) << " "
                    << (anim->drawSkeleton ? 1 : 0) << " " << anim->speed << " "
                    << (anim->skeletonName.empty() ? "Sentinel_Skeleton" : anim->skeletonName) << " "
                    << (anim->activeClipName.empty() ? "Idle" : anim->activeClipName) << "\n";
                out << "  ANIMATOR_EXT " << (anim->enableFootIK ? 1 : 0) << " " << (anim->enableClothSpring ? 1 : 0) << " "
                    << (anim->useMotionMatching ? 1 : 0) << " "
                    << anim->lookAtTarget.x << " " << anim->lookAtTarget.y << " " << anim->lookAtTarget.z << " "
                    << anim->lookAtWeight << "\n";
            }
            if (const auto* mt = reg.tryGet<ecs::MotionTrackComponent>(e))
            {
                out << "  MOTIONTRACK " << (mt->playing ? 1 : 0) << " " << (mt->looping ? 1 : 0) << " "
                    << (mt->animateColor ? 1 : 0) << " " << mt->duration << " " << mt->playbackSpeed << "\n";
                for (const auto& k : mt->keyframes)
                {
                    out << "  MOTIONKEY " << k.time << " "
                        << k.position.x << " " << k.position.y << " " << k.position.z << " "
                        << k.rotationDeg.x << " " << k.rotationDeg.y << " " << k.rotationDeg.z << " "
                        << k.scale.x << " " << k.scale.y << " " << k.scale.z << " "
                        << k.colorTint.x << " " << k.colorTint.y << " " << k.colorTint.z << " " << k.colorTint.w << " "
                        << static_cast<int>(k.ease) << "\n";
                }
            }
            if (const auto* vc = reg.tryGet<ecs::VesselComponent>(e); vc && !vc->className.empty())
            {
                out << "  VESSEL " << vc->className << " ";
                if (vc->instance) out << ClassRegistry::instance().serializeProperties(*vc->instance);
                out << "\n";
            }
            if (const auto* lgt = reg.tryGet<ecs::LightComponent>(e))
            {
                out << "  LIGHT " << static_cast<int>(lgt->type) << " " << (lgt->enabled ? 1 : 0) << " "
                    << (lgt->castShadows ? 1 : 0) << " "
                    << lgt->color.x << " " << lgt->color.y << " " << lgt->color.z << " "
                    << lgt->intensity << " " << lgt->range << " " << lgt->innerConeDeg << " " << lgt->outerConeDeg << "\n";
            }
            if (const auto* rb = reg.tryGet<ecs::RigidBodyComponent>(e))
            {
                out << "  RIGIDBODY " << static_cast<int>(rb->type) << " " << rb->mass << " "
                    << (rb->useGravity ? 1 : 0) << " " << (rb->freezeRotation ? 1 : 0) << " "
                    << rb->restitution << " " << rb->friction << " " << rb->linearDamping << " " << rb->angularDamping << " "
                    << rb->velocity.x << " " << rb->velocity.y << " " << rb->velocity.z << " "
                    << rb->angularVelocity.x << " " << rb->angularVelocity.y << " " << rb->angularVelocity.z << "\n";
            }
            if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
            {
                out << "  COLLIDER " << static_cast<int>(col->shape) << " "
                    << col->halfExtents.x << " " << col->halfExtents.y << " " << col->halfExtents.z << " "
                    << col->radius << " " << col->height << " "
                    << col->offset.x << " " << col->offset.y << " " << col->offset.z << " "
                    << (col->isTrigger ? 1 : 0) << "\n";
            }
            if (const auto* beh = reg.tryGet<ecs::BehaviorComponent>(e))
            {
                out << "  BEHAVIOR " << static_cast<int>(beh->type) << " " << (beh->enabled ? 1 : 0) << " "
                    << beh->axis.x << " " << beh->axis.y << " " << beh->axis.z << " "
                    << beh->speed << " " << beh->amplitude << " " << beh->phase << "\n";
            }
            if (const auto* aud = reg.tryGet<ecs::AudioSourceComponent>(e))
            {
                out << "  AUDIO " << (aud->playOnCollision ? 1 : 0) << " " << aud->volume << " " << aud->pitch << "\n";
            }
            if (const auto* em = reg.tryGet<ecs::EmberEmitterComponent>(e))
            {
                out << "  EMBER " << static_cast<int>(em->settings.preset) << " " << (em->settings.enabled ? 1 : 0) << " "
                    << em->settings.emitRate << " " << em->settings.localOffset.x << " "
                    << em->settings.localOffset.y << " " << em->settings.localOffset.z << "\n";
            }
            if (const auto* cc = reg.tryGet<ecs::ConduitComponent>(e))
            {
                out << "  CONDUIT " << (cc->graph.enabled ? 1 : 0) << " " << escapeStr(cc->graph.name) << "\n";
            }
            if (const auto* sc = reg.tryGet<ecs::ScriptComponent>(e); sc && !sc->scriptPath.empty())
            {
                out << "  SCRIPT " << (sc->enabled ? 1 : 0) << " " << escapeStr(sc->scriptPath) << "\n";
            }
            if (const auto* nav = reg.tryGet<ecs::NavAgentComponent>(e))
            {
                out << "  NAVAGENT " << (nav->enabled ? 1 : 0) << " " << nav->moveSpeed << " "
                    << nav->walkClip << " " << nav->idleClip << " " << nav->waypoints.size();
                for (const auto& wp : nav->waypoints) out << " " << wp.x << " " << wp.y << " " << wp.z;
                out << "\n";
            }
            if (const auto* hair = reg.tryGet<ecs::HairStrandComponent>(e))
            {
                out << "  HAIRSTAND " << (hair->enabled ? 1 : 0) << " " << hair->strandCount << " "
                    << hair->segmentsPerStrand << " " << hair->strandLength << " " << hair->baseWidth << " "
                    << hair->damping << " " << hair->windScale << " "
                    << hair->rootColor.x << " " << hair->rootColor.y << " " << hair->rootColor.z << " "
                    << hair->tipColor.x << " " << hair->tipColor.y << " " << hair->tipColor.z << " "
                    << (hair->attachBoneName.empty() ? "Head" : hair->attachBoneName) << "\n";
            }
            if (const auto* cl = reg.tryGet<ecs::ClimbableSurfaceComponent>(e))
            {
                out << "  CLIMBABLE " << (cl->enabled ? 1 : 0) << " "
                    << cl->halfExtents.x << " " << cl->halfExtents.y << " " << cl->halfExtents.z << " "
                    << cl->wallNormal.x << " " << cl->wallNormal.y << " " << cl->wallNormal.z << " "
                    << cl->climbSpeed << " " << (cl->requiresIceAxe ? 1 : 0) << "\n";
            }
            if (const auto* rp = reg.tryGet<ecs::RopeTetherComponent>(e))
            {
                out << "  ROPETETHER " << (rp->enabled ? 1 : 0) << " " << (rp->tethered ? 1 : 0) << " "
                    << rp->restLength << " " << rp->stiffness << " "
                    << (rp->targetEntityName.empty() ? "-" : rp->targetEntityName) << "\n";
            }
            if (const auto* wz = reg.tryGet<ecs::WindZoneComponent>(e))
            {
                out << "  WINDZONE " << (wz->enabled ? 1 : 0) << " " << (wz->isRadial ? 1 : 0) << " "
                    << wz->radius << " " << wz->strength << " "
                    << wz->direction.x << " " << wz->direction.y << " " << wz->direction.z << " "
                    << wz->turbulence << "\n";
            }
            if (const auto* bu = reg.tryGet<ecs::BuoyancyComponent>(e))
            {
                out << "  BUOYANCY " << (bu->enabled ? 1 : 0) << " "
                    << bu->buoyancyForce << " " << bu->waterLinearDrag << " " << bu->waterAngularDrag << " "
                    << bu->submergeOffset << " " << bu->waveTiltStrength << "\n";
            }
            if (const auto* mtc = reg.tryGet<ecs::MorphTargetComponent>(e))
            {
                out << "  MORPHTARGET " << (mtc->enabled ? 1 : 0) << " " << mtc->weights.size();
                for (f32 w : mtc->weights) out << " " << w;
                out << "\n";
            }
            if (const auto* epc = reg.tryGet<ecs::EntityPartComponent>(e))
            {
                out << "  ENTITYPART_COUNT " << epc->parts.size() << "\n";
                auto tok = [](const std::string& s) {
                    if (s.empty()) return std::string("-");
                    std::string r = s;
                    for (char& ch : r) if (ch == ' ' || ch == '\t' || ch == '\n') ch = '_';
                    return r;
                };
                for (const auto& p : epc->parts)
                {
                    out << "  ENTITYPART " << tok(p.name) << " " << tok(p.attachBoneName) << " "
                        << p.localOffset.x << " " << p.localOffset.y << " " << p.localOffset.z << " "
                        << p.halfExtents.x << " " << p.halfExtents.y << " " << p.halfExtents.z << " "
                        << p.hp << " " << p.maxHp << " " << p.damageMultiplier << " " << p.armorMitigation << " "
                        << (p.isWeakPoint ? 1 : 0) << " " << (p.detachable ? 1 : 0) << " " << (p.detached ? 1 : 0) << " "
                        << tok(p.childEntityName) << " " << tok(p.detachLootTag) << "\n";
                }
            }
        }
        return out.str();
    }

    Result<void> SceneSerializer::deserializeFromString(const std::string& text, Scene& outScene, AssetManager& assets)
    {
        std::istringstream in(text);
        std::string header;
        int version = 0;
        if (!(in >> header >> version) || header != "ACHERON_SCENE")
            return std::unexpected("Invalid Acheron scene header.");

        const LandscapeData preservedLandscape = outScene.landscape();
        outScene.clear();
        if (preservedLandscape.active) outScene.landscape() = preservedLandscape;
        outScene.environment() = EnvironmentSettings{};

        std::vector<ecs::EntityId> created;
        std::vector<std::pair<ecs::EntityId, i32>> pendingParents;
        ecs::EntityId current = ecs::kNullEntity;

        std::string line;
        std::getline(in, line);
        while (std::getline(in, line))
        {
            if (line.empty()) continue;
            std::istringstream ls(line);
            std::string key;
            ls >> key;

            if (key == "SCENE_NAME")
            {
                std::string name; std::getline(ls >> std::ws, name);
                outScene.setName(name);
            }
            else if (key == "DIRECTIVE")
            {
                std::string clsName, propData;
                ls >> clsName;
                std::getline(ls >> std::ws, propData);
                outScene.setDirectiveClass(clsName);
                if (auto* dir = outScene.directive(); dir && !propData.empty())
                    ClassRegistry::instance().deserializeProperties(*dir, propData);
            }
            else if (key == "ENV_SUN")
            {
                auto& e = outScene.environment();
                ls >> e.sunAzimuthDeg >> e.sunElevationDeg >> e.sunColor.x >> e.sunColor.y >> e.sunColor.z >> e.sunIntensity;
            }
            else if (key == "ENV_SKY")
            {
                auto& e = outScene.environment();
                ls >> e.skyZenith.x >> e.skyZenith.y >> e.skyZenith.z
                   >> e.skyHorizon.x >> e.skyHorizon.y >> e.skyHorizon.z
                   >> e.groundBounce.x >> e.groundBounce.y >> e.groundBounce.z >> e.ambientIblStrength;
            }
            else if (key == "ENV_FOG")
            {
                auto& e = outScene.environment();
                ls >> e.fogStart >> e.fogDensity;
            }
            else if (key == "ENV_SHADOW")
            {
                auto& e = outScene.environment();
                int en = 1;
                ls >> en >> e.shadowStrength >> e.shadowBias >> e.shadowNormalBias >> e.shadowOrthoHalfSize;
                e.shadowsEnabled = (en != 0);
            }
            else if (key == "ENV_PHYSICS")
            {
                auto& e = outScene.environment();
                int gp = 1;
                ls >> e.gravity.x >> e.gravity.y >> e.gravity.z >> gp >> e.groundPlaneY;
                e.groundPlaneEnabled = (gp != 0);
            }
            else if (key == "ENV_WORLD")
            {
                auto& e = outScene.environment();
                ls >> e.cloudCoverage >> e.cloudSpeed >> e.windStrength >> e.waterLevel;
            }
            else if (key == "ENV_WORLD_V11")
            {
                auto& e = outScene.environment();
                ls >> e.cloudType >> e.cloudAltitude >> e.cloudThickness >> e.cloudShadowStrength
                   >> e.aerialPerspectiveStrength >> e.windDirectionXZ.x >> e.windDirectionXZ.y
                   >> e.oceanWaveAmplitude >> e.oceanWaveChoppiness >> e.oceanFoamStrength;
            }
            else if (key == "ENTITY")
            {
                current = outScene.createEntity("Entity");
                created.push_back(current);
            }
            else if (current.isValid())
            {
                auto& reg = outScene.registry();
                if (key == "TAG")
                {
                    int act = 1; std::string name;
                    ls >> act; std::getline(ls >> std::ws, name);
                    auto& tag = reg.get<ecs::TagComponent>(current);
                    tag.active = (act != 0); tag.name = name;
                }
                else if (key == "TRANSFORM")
                {
                    auto& tr = reg.get<ecs::TransformComponent>(current);
                    i32 parentIdx = -1;
                    ls >> tr.position.x >> tr.position.y >> tr.position.z
                       >> tr.rotation.x >> tr.rotation.y >> tr.rotation.z >> tr.rotation.w
                       >> tr.scale.x >> tr.scale.y >> tr.scale.z >> parentIdx;
                    tr.rotation = tr.rotation.normalized();
                    if (parentIdx >= 0) pendingParents.emplace_back(current, parentIdx);
                }
                else if (key == "MESH")
                {
                    int vis = 1, sh = 1, wf = 0, useSub = 1;
                    ecs::MeshRendererComponent mr;
                    ls >> vis >> sh >> wf
                       >> mr.colorTint.x >> mr.colorTint.y >> mr.colorTint.z >> mr.colorTint.w
                       >> mr.meshName >> mr.materialName;
                    if (ls >> useSub) mr.useMeshSubmeshMaterials = (useSub != 0);
                    mr.visible = (vis != 0); mr.castShadows = (sh != 0); mr.wireframe = (wf != 0);
                    mr.mesh = assets.findMesh(mr.meshName);
                    if (!mr.mesh.isValid()) mr.mesh = assets.findMesh("Cube");
                    mr.material = assets.findMaterial(mr.materialName);
                    if (!mr.material.isValid()) mr.material = assets.findMaterial("StudioGrid");
                    reg.emplace<ecs::MeshRendererComponent>(current, mr);
                }
                else if (key == "ANIMATOR")
                {
                    int pl = 1, lp = 1, ds = 0;
                    ecs::AnimatorComponent anim;
                    ls >> pl >> lp >> ds >> anim.speed >> anim.skeletonName >> anim.activeClipName;
                    anim.playing = (pl != 0); anim.looping = (lp != 0); anim.drawSkeleton = (ds != 0);
                    anim.skeleton = assets.findSkeleton(anim.skeletonName);
                    reg.emplace<ecs::AnimatorComponent>(current, anim);
                }
                else if (key == "ANIMATOR_EXT")
                {
                    if (auto* anim = reg.tryGet<ecs::AnimatorComponent>(current))
                    {
                        int fik = 1, csp = 1, mm = 0;
                        ls >> fik >> csp >> mm >> anim->lookAtTarget.x >> anim->lookAtTarget.y >> anim->lookAtTarget.z >> anim->lookAtWeight;
                        anim->enableFootIK      = (fik != 0);
                        anim->enableClothSpring = (csp != 0);
                        anim->useMotionMatching = (mm != 0);
                    }
                }
                else if (key == "MOTIONTRACK")
                {
                    int pl = 1, lp = 1, ac = 0;
                    ecs::MotionTrackComponent mt;
                    ls >> pl >> lp >> ac >> mt.duration >> mt.playbackSpeed;
                    mt.playing = (pl != 0); mt.looping = (lp != 0); mt.animateColor = (ac != 0);
                    reg.emplace<ecs::MotionTrackComponent>(current, std::move(mt));
                }
                else if (key == "MOTIONKEY")
                {
                    if (auto* mt = reg.tryGet<ecs::MotionTrackComponent>(current))
                    {
                        MotionKeyframe k{}; int ez = 1;
                        ls >> k.time >> k.position.x >> k.position.y >> k.position.z
                           >> k.rotationDeg.x >> k.rotationDeg.y >> k.rotationDeg.z
                           >> k.scale.x >> k.scale.y >> k.scale.z
                           >> k.colorTint.x >> k.colorTint.y >> k.colorTint.z >> k.colorTint.w >> ez;
                        k.ease = static_cast<EaseMode>(ez);
                        mt->keyframes.push_back(k);
                    }
                }
                else if (key == "VESSEL")
                {
                    std::string clsName, propData;
                    ls >> clsName;
                    std::getline(ls >> std::ws, propData);
                    ecs::VesselComponent vc;
                    vc.instantiate(clsName, current);
                    if (vc.instance && !propData.empty())
                        ClassRegistry::instance().deserializeProperties(*vc.instance, propData);
                    reg.emplace<ecs::VesselComponent>(current, std::move(vc));
                }
                else if (key == "LIGHT")
                {
                    int type = 1, en = 1, sh = 1;
                    ecs::LightComponent lc;
                    ls >> type >> en >> sh >> lc.color.x >> lc.color.y >> lc.color.z
                       >> lc.intensity >> lc.range >> lc.innerConeDeg >> lc.outerConeDeg;
                    lc.type = static_cast<ecs::LightType>(type); lc.enabled = (en != 0); lc.castShadows = (sh != 0);
                    reg.emplace<ecs::LightComponent>(current, lc);
                }
                else if (key == "RIGIDBODY")
                {
                    int type = 1, grav = 1, frz = 0; f32 mass = 1.0f;
                    ecs::RigidBodyComponent rb;
                    ls >> type >> mass >> grav >> frz
                       >> rb.restitution >> rb.friction >> rb.linearDamping >> rb.angularDamping
                       >> rb.velocity.x >> rb.velocity.y >> rb.velocity.z
                       >> rb.angularVelocity.x >> rb.angularVelocity.y >> rb.angularVelocity.z;
                    rb.setType(static_cast<ecs::BodyType>(type)); rb.setMass(mass);
                    rb.useGravity = (grav != 0); rb.freezeRotation = (frz != 0);
                    reg.emplace<ecs::RigidBodyComponent>(current, rb);
                }
                else if (key == "COLLIDER")
                {
                    int shape = 0, trig = 0;
                    ecs::ColliderComponent col;
                    ls >> shape >> col.halfExtents.x >> col.halfExtents.y >> col.halfExtents.z
                       >> col.radius >> col.height >> col.offset.x >> col.offset.y >> col.offset.z >> trig;
                    col.shape = static_cast<ecs::ColliderShape>(shape); col.isTrigger = (trig != 0);
                    reg.emplace<ecs::ColliderComponent>(current, col);
                    if (auto* rb = reg.tryGet<ecs::RigidBodyComponent>(current))
                        PhysicsWorld::recalculateInertia(*rb, col, reg.get<ecs::TransformComponent>(current).scale);
                }
                else if (key == "BEHAVIOR")
                {
                    int type = 0, en = 1;
                    ecs::BehaviorComponent beh;
                    ls >> type >> en >> beh.axis.x >> beh.axis.y >> beh.axis.z >> beh.speed >> beh.amplitude >> beh.phase;
                    beh.type = static_cast<ecs::BehaviorType>(type); beh.enabled = (en != 0);
                    reg.emplace<ecs::BehaviorComponent>(current, beh);
                }
                else if (key == "AUDIO")
                {
                    int poc = 1;
                    ecs::AudioSourceComponent aud;
                    ls >> poc >> aud.volume >> aud.pitch;
                    aud.playOnCollision = (poc != 0);
                    reg.emplace<ecs::AudioSourceComponent>(current, aud);
                }
                else if (key == "EMBER")
                {
                    int pr = 0, en = 1; f32 rate = 30.0f; Vec3 off{};
                    ls >> pr >> en >> rate >> off.x >> off.y >> off.z;
                    ecs::EmberEmitterComponent em;
                    em.settings = EmberEmitterSettings::fromPreset(static_cast<EmberPreset>(pr));
                    em.settings.enabled = (en != 0); em.settings.emitRate = rate; em.settings.localOffset = off;
                    reg.emplace<ecs::EmberEmitterComponent>(current, std::move(em));
                }
                else if (key == "CONDUIT")
                {
                    int en = 1; std::string gName;
                    ls >> en; std::getline(ls >> std::ws, gName);
                    ecs::ConduitComponent cc;
                    if (gName == "FloatingStoneOscillator") cc.graph = ConduitGraph::createFloatingStonePreset();
                    else if (gName == "InteractiveBeaconToggle") cc.graph = ConduitGraph::createInteractiveBeaconPreset();
                    else cc.graph = ConduitGraph::createProximityAltarPreset();
                    cc.graph.enabled = (en != 0);
                    reg.emplace<ecs::ConduitComponent>(current, std::move(cc));
                }
                else if (key == "SCRIPT")
                {
                    int en = 1; std::string path;
                    ls >> en; std::getline(ls >> std::ws, path);
                    ecs::ScriptComponent sc;
                    sc.enabled    = (en != 0);
                    sc.scriptPath = path;
                    reg.emplace<ecs::ScriptComponent>(current, std::move(sc));
                }
                else if (key == "NAVAGENT")
                {
                    int en = 1; usize count = 0;
                    ecs::NavAgentComponent nav;
                    ls >> en >> nav.moveSpeed >> nav.walkClip >> nav.idleClip >> count;
                    nav.enabled = (en != 0);
                    for (usize wi = 0; wi < count; ++wi)
                    {
                        Vec3 wp{}; ls >> wp.x >> wp.y >> wp.z;
                        nav.waypoints.push_back(wp);
                    }
                    reg.emplace<ecs::NavAgentComponent>(current, std::move(nav));
                }
                else if (key == "HAIRSTAND")
                {
                    int en = 1;
                    ecs::HairStrandComponent hair;
                    ls >> en >> hair.strandCount >> hair.segmentsPerStrand >> hair.strandLength >> hair.baseWidth
                       >> hair.damping >> hair.windScale
                       >> hair.rootColor.x >> hair.rootColor.y >> hair.rootColor.z
                       >> hair.tipColor.x >> hair.tipColor.y >> hair.tipColor.z >> hair.attachBoneName;
                    hair.enabled = (en != 0);
                    reg.emplace<ecs::HairStrandComponent>(current, std::move(hair));
                }
                else if (key == "CLIMBABLE")
                {
                    int en = 1, axe = 0;
                    ecs::ClimbableSurfaceComponent cl;
                    ls >> en >> cl.halfExtents.x >> cl.halfExtents.y >> cl.halfExtents.z
                       >> cl.wallNormal.x >> cl.wallNormal.y >> cl.wallNormal.z >> cl.climbSpeed >> axe;
                    cl.enabled = (en != 0); cl.requiresIceAxe = (axe != 0);
                    reg.emplace<ecs::ClimbableSurfaceComponent>(current, std::move(cl));
                }
                else if (key == "ROPETETHER")
                {
                    int en = 1, teth = 0; std::string tgt;
                    ecs::RopeTetherComponent rp;
                    ls >> en >> teth >> rp.restLength >> rp.stiffness >> tgt;
                    rp.enabled = (en != 0); rp.tethered = (teth != 0);
                    rp.targetEntityName = (tgt == "-") ? "" : tgt;
                    reg.emplace<ecs::RopeTetherComponent>(current, std::move(rp));
                }
                else if (key == "WINDZONE")
                {
                    int en = 1, rad = 0;
                    ecs::WindZoneComponent wz;
                    ls >> en >> rad >> wz.radius >> wz.strength >> wz.direction.x >> wz.direction.y >> wz.direction.z >> wz.turbulence;
                    wz.enabled = (en != 0); wz.isRadial = (rad != 0);
                    reg.emplace<ecs::WindZoneComponent>(current, wz);
                }
                else if (key == "BUOYANCY")
                {
                    int en = 1;
                    ecs::BuoyancyComponent bu;
                    ls >> en >> bu.buoyancyForce >> bu.waterLinearDrag >> bu.waterAngularDrag >> bu.submergeOffset >> bu.waveTiltStrength;
                    bu.enabled = (en != 0);
                    reg.emplace<ecs::BuoyancyComponent>(current, bu);
                }
                else if (key == "MORPHTARGET")
                {
                    int en = 1; usize cnt = 0;
                    ecs::MorphTargetComponent mtc;
                    ls >> en >> cnt;
                    mtc.enabled = (en != 0);
                    mtc.weights.resize(cnt, 0.0f);
                    for (usize wi = 0; wi < cnt; ++wi) ls >> mtc.weights[wi];
                    mtc.dirty = true;
                    reg.emplace<ecs::MorphTargetComponent>(current, std::move(mtc));
                }
                else if (key == "ENTITYPART_COUNT")
                {
                    usize cnt = 0; ls >> cnt;
                    ecs::EntityPartComponent epc;
                    epc.parts.reserve(cnt);
                    reg.emplace<ecs::EntityPartComponent>(current, std::move(epc));
                }
                else if (key == "ENTITYPART")
                {
                    auto* epc = reg.tryGet<ecs::EntityPartComponent>(current);
                    if (!epc)
                    {
                        reg.emplace<ecs::EntityPartComponent>(current, ecs::EntityPartComponent{});
                        epc = reg.tryGet<ecs::EntityPartComponent>(current);
                    }
                    ecs::EntityPartSpec p{};
                    std::string nm, bn, ce, lt;
                    int wp = 0, dch = 1, dtd = 0;
                    ls >> nm >> bn
                       >> p.localOffset.x >> p.localOffset.y >> p.localOffset.z
                       >> p.halfExtents.x >> p.halfExtents.y >> p.halfExtents.z
                       >> p.hp >> p.maxHp >> p.damageMultiplier >> p.armorMitigation
                       >> wp >> dch >> dtd >> ce >> lt;
                    p.name            = (nm == "-") ? "" : nm;
                    p.attachBoneName  = (bn == "-") ? "" : bn;
                    p.isWeakPoint     = (wp != 0);
                    p.detachable      = (dch != 0);
                    p.detached        = (dtd != 0);
                    p.childEntityName = (ce == "-") ? "" : ce;
                    p.detachLootTag   = (lt == "-") ? "" : lt;
                    epc->parts.push_back(std::move(p));
                }
            }
        }

        for (const auto& [child, pIdx] : pendingParents)
        {
            if (pIdx >= 0 && static_cast<usize>(pIdx) < created.size())
                outScene.setParent(child, created[static_cast<usize>(pIdx)], false);
        }

        outScene.updateAnimations(0.0f, assets, false);
        outScene.updateWorldTransforms();
        return {};
    }

    Result<void> SceneSerializer::saveToFile(const Scene& scene, const AssetManager& assets, const std::string& filePath)
    {
        std::ofstream f(filePath, std::ios::trunc);
        if (!f.is_open()) return std::unexpected("Cannot open file for writing: " + filePath);
        f << serializeToString(scene, assets);
        if (!f.good()) return std::unexpected("Write error saving scene: " + filePath);

        if (scene.landscape().active)
        {
            std::filesystem::path tp(filePath);
            tp.replace_extension(".achterrain");
            (void)scene.landscape().saveToFile(tp.string());
        }

        ACH_LOG_INFO("Scene", "Saved scene '{}' to '{}'.", scene.name(), filePath);
        return {};
    }

    Result<void> SceneSerializer::loadFromFile(const std::string& filePath, Scene& outScene, AssetManager& assets)
    {
        std::ifstream f(filePath);
        if (!f.is_open()) return std::unexpected("Cannot open scene file: " + filePath);
        std::stringstream ss; ss << f.rdbuf();
        auto res = deserializeFromString(ss.str(), outScene, assets);

        std::filesystem::path tp(filePath);
        tp.replace_extension(".achterrain");
        std::error_code ec;
        if (res && std::filesystem::exists(tp, ec))
        {
            if (outScene.landscape().loadFromFile(tp.string()))
            {
                outScene.landscape().rebuildAndUpload(assets, "CitadelLandscape");
                outScene.navGrid().bake(outScene);
            }
        }

        if (res) ACH_LOG_INFO("Scene", "Loaded scene '{}' from '{}'.", outScene.name(), filePath);
        return res;
    }
}

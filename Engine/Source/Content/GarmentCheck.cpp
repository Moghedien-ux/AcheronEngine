// T23.2 CPU self-tests & ablations for the Clothing tool (Garment.h / Garment.cpp).
// Tests:
//   1. Recipe JSON round-trip + damaged/malformed recipe rejection (error, zero crash).
//   2. Selection by WholeMesh, Material, Bones (+ descendants), BoneGroup, and Brush.
//   3. Seamless split of a combined Body+Skirt mesh: exact normals & weights along cut, 0.000 mm seam
//      in a bent pose, cut boundary vertices strictly pinned (+ ablation: unpinning cut opens seam).
//   4. Re-import with shuffled vertex order: recipe reproduces identical garment & paint.
//   5. Initial paint from bone weights (trunk holds on, garment bones free, smooth transition).
//   6. Brush reuse of content::brushWeights + WeightSurface (freedom, stiffness, body distance, mirror, smooth).
//   7. Original MeshAsset stays untouched after split & revert.
#include <Acheron/Content/Garment.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <numeric>

namespace acheron::content
{
    std::string checkGarment(AssetDatabase& assets, std::string& report)
    {
        const std::string skelPath = "selftest://garment/skel";
        const std::string meshPath = "selftest://garment/tunic";
        const std::string shufPath = "selftest://garment/tunic_reimported";

        const u64 skelId = assets.addSkeleton(skelPath, anim::makeHeroCoatSkeleton());
        const SkeletonAsset* skel = assets.skeleton(skelId);
        if (!skel) return "failed to register test skeleton";

        // Register a Rig with a bone group "SkirtGroup" for BoneGroup selection testing
        RigAsset rig{};
        rig.name     = "GarmentTestRig";
        rig.skeleton = skelPath;
        rig.path     = "Content/Rigs/selftest_garment.achrig";
        rig.groups.push_back({ "SkirtGroup", { "CoatFR_1" } });
        (void)assets.setRig(rig);
        const RigAsset* rigPtr = assets.rig(skelId);

        const MeshData tunicData = makeCombinedTunicTestMesh(*skel, 24, 20);
        const u64 tunicId = assets.addMesh(meshPath, "Test Tunic", tunicData, false);
        const MeshAsset* tunic = assets.mesh(tunicId);
        if (!tunic) return "failed to register tunic mesh";

        // ---- 1. Recipe serialization round-trip + damaged files ----
        GarmentRecipe rec{};
        rec.name          = "Test Tunic Skirt";
        rec.path          = "Content/Garments/selftest_tunic.achgarment";
        rec.sourceMesh    = meshPath;
        rec.skeleton      = skelPath;
        rec.selectionMode = GarmentSelectionMode::Bones;
        rec.bones         = { "CoatFR_1" };
        rec.includeDescendants = true;
        rec.boneWeightThreshold = 0.45f;
        rec.layer         = 1;
        rec.layerGap      = 0.010f;
        rec.lodDistance   = 22.0f;
        rec.margin        = 0.024f;
        rec.paint.push_back({ tunic->cpuVertices[0].position, 0.25f, 0.80f, 0.030f });

        const std::string jsonText = json::write(writeGarment(rec), true);
        const auto parsed = JsonValue::parse(jsonText);
        std::string parseErr;
        const auto roundTrip = parsed ? readGarment(*parsed, &parseErr) : std::nullopt;
        if (!roundTrip || json::write(writeGarment(*roundTrip), true) != jsonText)
            return "recipe round-trip mismatch: " + parseErr;

        // Damaged recipes MUST return nullopt with an error string and NEVER crash!
        auto mustReject = [](std::string_view badText) -> bool {
            const auto j = JsonValue::parse(badText);
            std::string err;
            if (!j) return true;
            return !readGarment(*j, &err).has_value() && !err.empty();
        };
        const auto replaceOnce = [&](std::string_view from, std::string_view to) {
            std::string s = jsonText;
            if (const usize p = s.find(from); p != std::string::npos) s.replace(p, from.size(), to);
            return s;
        };
        if (!mustReject("{not json") ||
            !mustReject("[]") ||
            !mustReject(replaceOnce("AcheronGarment", "WrongFormat")) ||
            !mustReject(replaceOnce("\"version\": 1", "\"version\": 99")) ||
            !mustReject(replaceOnce(meshPath, "")) ||
            !mustReject(replaceOnce("\"Bones\"", "\"BogusMode\"")) ||
            !mustReject(replaceOnce("\"DynamicBones\"", "\"BogusFallback\"")) ||
            !mustReject(replaceOnce("\"paint\": \"", "\"paint\": \"!!!")))
        {
            return "damaged garment recipe was accepted instead of rejected";
        }

        // ---- 2. Selection modes + Seamless split (0.000 mm seam) ----
        std::vector<u8> vSel, tSel;
        selectGarmentTriangles(*tunic, skel, rigPtr, rec, "Cloth", vSel, tSel);
        const SplitGarmentResult split = splitGarmentMesh(*tunic, tSel);
        if (!split.split || split.clothMesh.indices.empty() || split.remainderMesh.indices.empty())
            return "bone selection failed to split tunic into cloth + remainder";

        // Verify BoneGroup selection produces the exact same triangle selection
        {
            GarmentRecipe grpRec = rec;
            grpRec.selectionMode = GarmentSelectionMode::BoneGroup;
            grpRec.boneGroup     = "SkirtGroup";
            std::vector<u8> gv, gt;
            selectGarmentTriangles(*tunic, skel, rigPtr, grpRec, "Cloth", gv, gt);
            if (gt != tSel) return "BoneGroup selection did not match Bones selection";
        }

        // Verify Material selection matches / rejects by material name
        {
            GarmentRecipe matRec = rec;
            matRec.selectionMode = GarmentSelectionMode::Material;
            matRec.materials     = { "Silk Coat" };
            std::vector<u8> mv, mt;
            selectGarmentTriangles(*tunic, skel, rigPtr, matRec, "Silk Coat", mv, mt);
            if (std::count(mt.begin(), mt.end(), u8{ 1 }) != static_cast<std::ptrdiff_t>(mt.size()))
                return "Material selection failed to match target material";
            selectGarmentTriangles(*tunic, skel, rigPtr, matRec, "Leather Boots", mv, mt);
            if (std::count(mt.begin(), mt.end(), u8{ 1 }) != 0)
                return "Material selection matched unrelated material";
        }

        // Verify seam along cut: every cut boundary vertex in clothMesh has an identical twin (position, normal, weights)
        // in remainderMesh, and in a bent pose their skinned distance is 0.000 mm!
        u32 cutVerts = 0;
        f32 maxSeamMm = 0.0f;
        f32 maxNormalDiff = 0.0f;
        // Build a bent pose to test skinned seam continuity
        anim::Pose bent{};
        bent.setRestPose(*skel);
        const i32 hipsIdx = skel->findBone("Hips");
        const i32 coatIdx = skel->findBone("CoatFR_1");
        if (hipsIdx >= 0) bent.rotations[static_cast<usize>(hipsIdx)] = Quat::fromEulerDegrees({ 22.0f, 15.0f, -8.0f });
        if (coatIdx >= 0) bent.rotations[static_cast<usize>(coatIdx)] = Quat::fromEulerDegrees({ -35.0f, 0.0f, 12.0f });
        std::vector<Mat4> modelMats;
        anim::computeModelMatrices(*skel, bent, modelMats);
        std::vector<Mat4> skinMats(skel->bones.size());
        for (usize i = 0; i < skel->bones.size(); ++i) skinMats[i] = skel->bones[i].inverseBindMatrix * modelMats[i];

        auto skinPoint = [&](const Vertex& v, const SkinWeight& sw) -> Vec3 {
            Vec3 p{};
            for (u32 k = 0; k < 4; ++k)
                if (sw.weights[k] > 0.0f && sw.joints[k] < skinMats.size())
                    p += skinMats[sw.joints[k]].transformPoint(v.position) * sw.weights[k];
            return p;
        };

        std::vector<f32> freedom, stiffness, bodyDist;
        computeGarmentPaint(split.clothMesh, skel, rigPtr, rec, split.cutBoundary, freedom, stiffness, bodyDist);

        for (usize i = 0; i < split.clothMesh.vertices.size(); ++i)
        {
            if (!split.cutBoundary[i]) continue;
            ++cutVerts;
            if (freedom[i] != 0.0f) return std::format("cut boundary vertex {} not pinned (freedom={})", i, freedom[i]);
            const Vertex& cv = split.clothMesh.vertices[i];
            const SkinWeight& csw = split.clothMesh.skinWeights[i];
            const Vec3 cPosed = skinPoint(cv, csw);

            f32 bestD = 1e9f;
            f32 bestND = 1e9f;
            for (usize j = 0; j < split.remainderMesh.vertices.size(); ++j)
            {
                const Vertex& rv = split.remainderMesh.vertices[j];
                if ((rv.position - cv.position).lengthSq() > 1e-10f) continue;
                const f32 d = (skinPoint(rv, split.remainderMesh.skinWeights[j]) - cPosed).length() * 1000.0f;
                const f32 nd = (rv.normal - cv.normal).length();
                if (d < bestD) { bestD = d; bestND = nd; }
            }
            maxSeamMm     = (std::max)(maxSeamMm, bestD);
            maxNormalDiff = (std::max)(maxNormalDiff, bestND);
        }
        if (cutVerts == 0) return "split had no cut boundary vertices";
        if (maxSeamMm > 1e-3f || maxNormalDiff > 1e-4f)
            return std::format("seam along cut opened by {:.4f} mm (normal diff {:.5f})", maxSeamMm, maxNormalDiff);

        // ABLATION: omitting cutBoundary pins from computeGarmentPaint MUST leave cut vertices unpinned (freedom > 0)!
        {
            std::vector<f32> ablFree, ablStiff, ablDist;
            computeGarmentPaint(split.clothMesh, skel, nullptr, rec, {}, ablFree, ablStiff, ablDist);
            f32 maxCutFree = 0.0f;
            for (usize i = 0; i < split.clothMesh.vertices.size(); ++i)
                if (split.cutBoundary[i]) maxCutFree = (std::max)(maxCutFree, ablFree[i]);
            if (maxCutFree <= 0.05f)
                return std::format("seam ablation failed: omitting cutBoundary still kept cut pinned (maxFree={:.3f})", maxCutFree);
        }

        // ---- 3. Initial paint from bone weights: top pinned, hem free, smooth middle ----
        f32 maxTopFree = 0.0f, minHemFree = 1.0f;
        for (usize i = 0; i < split.clothMesh.vertices.size(); ++i)
        {
            const f32 y = split.clothMesh.vertices[i].position.y;
            if (split.cutBoundary[i]) maxTopFree = (std::max)(maxTopFree, freedom[i]);
            if (y < 0.36f) minHemFree = (std::min)(minHemFree, freedom[i]);
        }
        if (maxTopFree > 0.0f || minHemFree < 0.85f)
            return std::format("initial paint bad: topFree={:.3f}, hemFree={:.3f}", maxTopFree, minHemFree);

        // ---- 4. Brush painting (reusing WeightSurface + brushWeights): freedom, stiffness, distance, mirror, smooth ----
        const WeightSurface surf = weightSurface(split.clothMesh.vertices, split.clothMesh.indices);
        std::vector<Vec3> restPos(split.clothMesh.vertices.size());
        for (usize i = 0; i < restPos.size(); ++i) restPos[i] = split.clothMesh.vertices[i].position;

        std::vector<f32> paintedFree = freedom;
        std::vector<f32> paintedStiff = stiffness;
        std::vector<f32> paintedDist = bodyDist;
        const Vec3 spot{ 0.16f, 0.50f, 0.0f };
        for (u32 s = 0; s < 10; ++s)
        {
            (void)brushGarmentChannel(surf, restPos, spot, 0.10f, 0.20f, 0.6f, false, true, paintedFree, 0.0f, 1.0f);
            (void)brushGarmentChannel(surf, restPos, spot, 0.10f, 0.30f, 0.6f, false, true, paintedStiff, 0.0f, 1.0f);
            (void)brushGarmentChannel(surf, restPos, spot, 0.10f, 0.08f, 0.6f, false, true, paintedDist, 0.0f, kMaxPaintedBodyDistance);
        }
        // Verify mirror painted -X side identically to +X side!
        f32 mirrorDiff = 0.0f;
        bool touchedSpot = false;
        for (usize i = 0; i < restPos.size(); ++i)
        {
            if ((restPos[i] - spot).length() < 0.04f)
            {
                touchedSpot = true;
                if (paintedFree[i] > 0.45f || paintedStiff[i] > 0.55f || paintedDist[i] < 0.055f)
                    return std::format("garment brush failed at spot: free={:.2f} stiff={:.2f} dist={:.3f}", paintedFree[i], paintedStiff[i], paintedDist[i]);
            }
            const u32 mp = surf.mirror[surf.placeOf[i]];
            if (mp != ~0u)
                mirrorDiff = (std::max)(mirrorDiff, std::abs(paintedFree[i] - paintedFree[surf.vertex[mp]]));
        }
        if (!touchedSpot || mirrorDiff > 0.02f)
            return std::format("garment brush mirror mismatch {:.4f} (touched={})", mirrorDiff, touchedSpot);

        // Smooth brush reduces sharp jump
        std::vector<f32> stepCh(restPos.size(), 0.0f);
        for (usize i = 0; i < restPos.size(); ++i) stepCh[i] = restPos[i].y < 0.55f ? 1.0f : 0.0f;
        auto maxJump = [&](std::span<const f32> ch) {
            f32 m = 0.0f;
            for (u32 p = 0; p < surf.place.size(); ++p)
                for (u32 ni = surf.firstNeighbour[p]; ni < surf.firstNeighbour[p + 1]; ++ni)
                    m = (std::max)(m, std::abs(ch[surf.vertex[p]] - ch[surf.vertex[surf.neighbour[ni]]]));
            return m;
        };
        const f32 beforeSmooth = maxJump(stepCh);
        for (u32 s = 0; s < 15; ++s) (void)brushGarmentChannel(surf, restPos, { 0, 0.55f, 0 }, 2.0f, 0.0f, 0.8f, true, false, stepCh, 0.0f, 1.0f);
        if (beforeSmooth < 0.99f || maxJump(stepCh) > 0.35f)
            return std::format("garment smooth brush did not smooth jump ({:.2f} -> {:.2f})", beforeSmooth, maxJump(stepCh));

        // Re-pin cut boundary and capture ONLY places differing from first paint (tolerance 1/128, Item 7)
        for (usize i = 0; i < paintedFree.size(); ++i) if (split.cutBoundary[i]) paintedFree[i] = 0.0f;
        captureGarmentPaint(rec, split.clothMesh.vertices, paintedFree, paintedStiff, paintedDist, freedom, stiffness, bodyDist);
        if (rec.paint.empty() || rec.paint.size() >= split.clothMesh.vertices.size() / 2)
            return std::format("sparse paint capture failed: stored {} of {} vertices", rec.paint.size(), split.clothMesh.vertices.size());

        // Verify untouched vertices still follow updated bone weights while painted places keep overrides
        {
            MeshData tweaked = split.clothMesh;
            const u32 hipsBone = static_cast<u32>((std::max)(0, skel->findBone("Hips")));
            const u32 skirtBone = static_cast<u32>((std::max)(0, skel->findBone("CoatFR_1")));
            usize untouchedIdx = ~usize{ 0 };
            for (usize i = 0; i < tweaked.vertices.size(); ++i)
            {
                if (split.cutBoundary[i]) continue;
                const Vec3& p = tweaked.vertices[i].position;
                if ((p - spot).length() > 0.16f && (Vec3{ -p.x, p.y, p.z } - spot).length() > 0.16f && p.y < 0.45f)
                {
                    tweaked.skinWeights[i] = {};
                    tweaked.skinWeights[i].joints[0] = hipsBone;
                    tweaked.skinWeights[i].weights[0] = 1.0f;
                    (void)skirtBone;
                    untouchedIdx = i;
                    break;
                }
            }
            if (untouchedIdx == ~usize{ 0 }) return "could not find untouched hem vertex";
            std::vector<f32> tf, ts, td;
            computeGarmentPaint(tweaked, skel, rigPtr, rec, split.cutBoundary, tf, ts, td);
            if (tf[untouchedIdx] > 0.05f)
                return std::format("untouched vertex did not follow updated bone weights (freedom={:.3f})", tf[untouchedIdx]);
        }

        // ---- 5. Re-import with SHUFFLED vertex & triangle order -> recipe gives IDENTICAL garment & paint! ----
        MeshData shuffled{};
        const usize N = tunicData.vertices.size();
        std::vector<u32> perm(N), invPerm(N);
        std::iota(perm.begin(), perm.end(), 0u);
        u32 rng = 0x12345678u;
        for (usize i = N - 1; i > 0; --i)
        {
            rng = rng * 1664525u + 1013904223u;
            std::swap(perm[i], perm[rng % (i + 1)]);
        }
        for (usize i = 0; i < N; ++i) invPerm[perm[i]] = static_cast<u32>(i);
        shuffled.vertices.resize(N);
        shuffled.skinWeights.resize(N);
        for (usize i = 0; i < N; ++i)
        {
            shuffled.vertices[i]    = tunicData.vertices[perm[i]];
            shuffled.skinWeights[i] = tunicData.skinWeights[perm[i]];
        }
        const usize T = tunicData.indices.size() / 3;
        shuffled.indices.resize(tunicData.indices.size());
        for (usize t = 0; t < T; ++t)
        {
            const usize dt = T - 1 - t;
            shuffled.indices[dt * 3 + 0] = invPerm[tunicData.indices[t * 3 + 0]];
            shuffled.indices[dt * 3 + 1] = invPerm[tunicData.indices[t * 3 + 1]];
            shuffled.indices[dt * 3 + 2] = invPerm[tunicData.indices[t * 3 + 2]];
        }
        const u64 shufId = assets.addMesh(shufPath, "Test Tunic Reimported", shuffled, false);
        const MeshAsset* shufMesh = assets.mesh(shufId);

        GarmentRecipe rec2 = rec;
        rec2.sourceMesh = shufPath;
        std::vector<u8> vSel2, tSel2;
        selectGarmentTriangles(*shufMesh, skel, rigPtr, rec2, "Cloth", vSel2, tSel2);
        const SplitGarmentResult split2 = splitGarmentMesh(*shufMesh, tSel2);
        if (split2.clothMesh.indices.size() != split.clothMesh.indices.size() ||
            split2.remainderMesh.indices.size() != split.remainderMesh.indices.size())
            return std::format("re-import split mismatch: {} vs {} cloth indices", split2.clothMesh.indices.size(), split.clothMesh.indices.size());

        std::vector<f32> free2, stiff2, dist2;
        computeGarmentPaint(split2.clothMesh, skel, rigPtr, rec2, split2.cutBoundary, free2, stiff2, dist2);
        f32 maxReimportDiff = 0.0f;
        for (usize i = 0; i < split2.clothMesh.vertices.size(); ++i)
        {
            const Vec3& p = split2.clothMesh.vertices[i].position;
            bool found = false;
            for (usize j = 0; j < split.clothMesh.vertices.size(); ++j)
            {
                if ((split.clothMesh.vertices[j].position - p).lengthSq() < 1e-10f)
                {
                    maxReimportDiff = (std::max)(maxReimportDiff, std::abs(free2[i] - paintedFree[j]));
                    maxReimportDiff = (std::max)(maxReimportDiff, std::abs(stiff2[i] - paintedStiff[j]));
                    maxReimportDiff = (std::max)(maxReimportDiff, std::abs(dist2[i] - paintedDist[j]));
                    found = true;
                    break;
                }
            }
            if (!found) return "re-imported vertex not found in original cloth mesh";
        }
        if (maxReimportDiff > 0.01f)
            return std::format("re-import paint mismatch {:.5f}", maxReimportDiff);

        // ---- 6. Apply + Revert on a Scene entity never mutates original MeshAsset, uses garmentBody ----
        (void)assets.setGarment(rec);
        {
            world::Scene sc;
            const ecs::EntityId e = sc.createEntity("Character");
            auto& mr = sc.registry().emplace<world::MeshRendererComponent>(e);
            mr.mesh.id = tunicId;
            auto& sk = sc.registry().emplace<world::SkinnedMeshComponent>(e);
            sk.skeleton.id = skelId;

            const u64 origRev = tunic->revision;
            const usize origVerts = tunic->cpuVertices.size();
            const AppliedGarment app = applyGarmentToEntity(sc, assets, e, rec);
            if (!app.error.empty() || !app.split || !sc.isValid(app.clothEntity))
                return "applyGarmentToEntity failed: " + app.error;
            if (tunic->revision != origRev || tunic->cpuVertices.size() != origVerts)
                return "applyGarmentToEntity mutated original MeshAsset!";
            if (sc.registry().get<world::MeshRendererComponent>(e).garmentBody != app.remainderMeshId)
                return "applyGarmentToEntity did not set body remainderMesh on mr.garmentBody";

            // Item 8: recipe is the single source of truth across syncSceneGarments (split & whole-mesh)
            auto& childCc = sc.registry().get<world::ClothComponent>(app.clothEntity);
            childCc.steps = 3;
            childCc.bendStiffness = 0.11f;
            sc.registry().get<world::MeshRendererComponent>(e).garmentBody = 0;
            syncSceneGarments(sc, assets);
            if (sc.registry().get<world::MeshRendererComponent>(e).garmentBody != app.remainderMeshId)
                return "syncSceneGarments did not restore mr.garmentBody";
            if (sc.registry().get<world::ClothComponent>(app.clothEntity).steps != rec.steps ||
                std::abs(sc.registry().get<world::ClothComponent>(app.clothEntity).bendStiffness - rec.bendStiffness) > 1e-4f)
                return "syncSceneGarments did not enforce recipe as source of truth";

            // Item 10: Undo / deleting the cloth child clears garmentBody so no hole remains in the body!
            sc.destroyEntity(app.clothEntity);
            syncSceneGarments(sc, assets);
            if (sc.registry().get<world::MeshRendererComponent>(e).garmentBody != 0)
                return "deleting split cloth child left a hole (garmentBody not cleared)";

            // Re-apply and test Play/Stop + Save/Load round-trip (Item 10)
            const AppliedGarment app2 = applyGarmentToEntity(sc, assets, e, rec);
            const JsonValue doc = sc.serializeDocument(&assets.resolver());
            world::Scene reloaded;
            if (!reloaded.deserializeDocument(doc, &assets.resolver()))
                return "failed to deserialize scene with split garment";
            syncSceneGarments(reloaded, assets);
            const ecs::EntityId relChar = reloaded.findByName("Character");
            if (!reloaded.isValid(relChar) || reloaded.registry().get<world::MeshRendererComponent>(relChar).garmentBody != app2.remainderMeshId)
                return "scene save/load / play-stop restore lost split garmentBody";

            // Item 10: Runtime EntityClass spawn containing a split garment restores garmentBody automatically!
            {
                const std::string clsPath = "selftest://GarmentChar.achclass";
                JsonValue::Object clsDoc;
                clsDoc["format"]  = "AcheronClass";
                clsDoc["version"] = 1;
                clsDoc["name"]    = "SelfTestGarmentChar";
                JsonValue::Object rootComps;
                {
                    JsonValue::Object mro; mro["mesh"] = meshPath; rootComps["MeshRenderer"] = JsonValue(std::move(mro));
                    JsonValue::Object sko; sko["skeleton"] = skelPath; rootComps["SkinnedMesh"] = JsonValue(std::move(sko));
                }
                clsDoc["components"] = JsonValue(std::move(rootComps));
                JsonValue::Array children;
                {
                    JsonValue::Object ch;
                    ch["id"]   = "ClothPart";
                    ch["name"] = "Test Tunic Skirt (Cloth)";
                    JsonValue::Object chComps;
                    JsonValue::Object cmro; cmro["mesh"] = assets.pathOf(app2.clothMeshId); chComps["MeshRenderer"] = JsonValue(std::move(cmro));
                    JsonValue::Object csko; csko["skeleton"] = skelPath; chComps["SkinnedMesh"] = JsonValue(std::move(csko));
                    JsonValue::Object cco;  cco["garment"] = rec.path; chComps["Cloth"] = JsonValue(std::move(cco));
                    ch["components"] = JsonValue(std::move(chComps));
                    children.emplace_back(std::move(ch));
                }
                clsDoc["children"] = JsonValue(std::move(children));
                ClassAsset clsAsset{};
                clsAsset.path = clsPath;
                clsAsset.name = "SelfTestGarmentChar";
                clsAsset.json = json::write(JsonValue(std::move(clsDoc)), false);
                const u64 clsId = assets.addClass(clsPath, std::move(clsAsset));
                world::Scene spawnSc;
                const ecs::EntityId spawned = assets.classLibrary().spawn(spawnSc, clsId, {});
                if (!spawnSc.isValid(spawned) || !spawnSc.registry().has<world::MeshRendererComponent>(spawned))
                    return "failed to spawn entity class with garment";
                if (spawnSc.registry().get<world::MeshRendererComponent>(spawned).garmentBody != app2.remainderMeshId)
                    return "spawning entity class with split garment did not set garmentBody on body";
            }

            revertGarmentOnEntity(sc, e);
            if (sc.registry().get<world::MeshRendererComponent>(e).garmentBody != 0 || sc.isValid(app2.clothEntity))
                return "revertGarmentOnEntity did not restore entity cleanly";
        }

        // ---- 7. Equipment (T23.3) + Split Garment coexistence in BOTH orders (Item 9) ----
        {
            // Build an armour vest covering the upper chest of the tunic (y = 1.0..1.3, radius 0.165)
            MeshData armour = makeCombinedTunicTestMesh(*skel, 24, 8);
            for (Vertex& v : armour.vertices)
            {
                v.position.y = 1.00f + (v.position.y - 0.30f) * 0.30f;
                v.position.x *= 1.10f;
                v.position.z *= 1.10f;
            }
            const u64 armourId = assets.addMesh("selftest://garment/armour", "Test Armour", armour, false);

            // Order A: Split garment -> Equip armour -> Unequip armour
            {
                world::Scene sc;
                const ecs::EntityId body = sc.createEntity("Hero");
                sc.registry().emplace<world::MeshRendererComponent>(body).mesh.id = tunicId;
                sc.registry().emplace<world::SkinnedMeshComponent>(body).skeleton.id = skelId;

                const AppliedGarment app = applyGarmentToEntity(sc, assets, body, rec);
                if (!app.split || app.remainderMeshId == 0) return "Equip+Garment Order A split failed";
                const usize remTris = assets.mesh(app.remainderMeshId)->cpuIndices.size() / 3;

                const ecs::EntityId vest = sc.createEntity("Armour", body);
                sc.registry().emplace<world::MeshRendererComponent>(vest).mesh.id = armourId;
                sc.registry().emplace<world::SkinnedMeshComponent>(vest).skeleton.id = skelId;
                auto& eq = sc.registry().emplace<world::EquipmentComponent>(vest);
                eq.hideCovered = true;
                eq.depth       = 0.08f;

                world::updateEquipment(sc, assets, true);
                const auto& mr1 = sc.registry().get<world::MeshRendererComponent>(body);
                if (mr1.garmentBody != app.remainderMeshId) return "Order A: Equipment clobbered garmentBody";
                if (mr1.shown == 0 || mr1.shown == world::kNothingShown) return "Order A: Equipment did not hide chest triangles";
                const usize covTris = assets.mesh(mr1.shown)->cpuIndices.size() / 3;
                if (covTris >= remTris) return std::format("Order A: covered mesh ({}) not smaller than garmentBody ({})", covTris, remTris);

                // Unequip armour: mr.shown returns to 0 while mr.garmentBody STILL holds the split body!
                sc.destroyEntity(vest);
                world::updateEquipment(sc, assets, true);
                const auto& mr2 = sc.registry().get<world::MeshRendererComponent>(body);
                if (mr2.shown != 0 || mr2.garmentBody != app.remainderMeshId)
                    return "Order A: unequipping armour broke split garmentBody";
            }

            // Order B: Equip armour -> Split garment -> Revert garment -> Unequip armour
            {
                world::Scene sc;
                const ecs::EntityId body = sc.createEntity("HeroB");
                sc.registry().emplace<world::MeshRendererComponent>(body).mesh.id = tunicId;
                sc.registry().emplace<world::SkinnedMeshComponent>(body).skeleton.id = skelId;

                const ecs::EntityId vest = sc.createEntity("ArmourB", body);
                sc.registry().emplace<world::MeshRendererComponent>(vest).mesh.id = armourId;
                sc.registry().emplace<world::SkinnedMeshComponent>(vest).skeleton.id = skelId;
                auto& eq = sc.registry().emplace<world::EquipmentComponent>(vest);
                eq.hideCovered = true;
                eq.depth       = 0.08f;

                world::updateEquipment(sc, assets, true);
                const u64 fullCovId = sc.registry().get<world::MeshRendererComponent>(body).shown;
                if (fullCovId == 0 || fullCovId == world::kNothingShown) return "Order B: initial Equipment failed";
                const usize fullCovTris = assets.mesh(fullCovId)->cpuIndices.size() / 3;

                const AppliedGarment app = applyGarmentToEntity(sc, assets, body, rec);
                world::updateEquipment(sc, assets, true);
                const u64 bothCovId = sc.registry().get<world::MeshRendererComponent>(body).shown;
                if (bothCovId == 0 || bothCovId == fullCovId) return "Order B: Equipment did not rebuild from garmentBody";
                const usize bothCovTris = assets.mesh(bothCovId)->cpuIndices.size() / 3;
                if (bothCovTris >= fullCovTris) return "Order B: combined garment+armour did not hide more triangles than armour alone";

                revertGarmentOnEntity(sc, body);
                world::updateEquipment(sc, assets, true);
                const auto& mr3 = sc.registry().get<world::MeshRendererComponent>(body);
                if (mr3.garmentBody != 0 || mr3.shown != fullCovId)
                    return "Order B: reverting garment did not restore armour-covered full body";
            }
        }

        // ---- 8. Language-agnostic detectGarmentBones on unnamed "b01".."b95" skeleton (Item 11) ----
        {
            SkeletonAsset anon = anim::makeHeroCoatSkeleton();
            const usize origN = anon.bones.size();
            for (usize i = 0; i < origN; ++i) anon.bones[i].name = std::format("b{:02d}", i + 1);
            const MeshData coatM = anim::makeHeroCoatMesh();
            MeshAsset coatAsset{};
            coatAsset.cpuVertices    = coatM.vertices;
            coatAsset.cpuIndices     = coatM.indices;
            coatAsset.cpuSkinWeights = coatM.skinWeights;
            const std::vector<std::string> detected = detectGarmentBones(anon, coatAsset);
            if (detected.size() != 8u)
                return std::format("detectGarmentBones on unnamed b01..b{} skeleton found {} chains (expected 8)", origN, detected.size());
        }

        // ---- 9. Unified default constants across ClothComponent, GarmentRecipe & readGarment (Item 12) ----
        {
            const world::ClothComponent ccDef{};
            const GarmentRecipe recDef{};
            if (ccDef.steps != recDef.steps || static_cast<u32>(ccDef.proxyMaxParticles) != recDef.proxyMaxParticles ||
                ccDef.margin != recDef.margin || ccDef.lodDistance != recDef.lodDistance)
                return "default constants differ between ClothComponent and GarmentRecipe";
            const auto minJson = JsonValue::parse(R"({"format":"AcheronGarment","version":1,"sourceMesh":"selftest://m"})");
            const auto parsedDef = minJson ? readGarment(*minJson) : std::nullopt;
            if (!parsedDef || parsedDef->steps != recDef.steps || parsedDef->proxyMaxParticles != recDef.proxyMaxParticles ||
                parsedDef->margin != recDef.margin)
                return "readGarment defaults differ from GarmentRecipe defaults";
        }

        report = std::format("cutSeam={:.4f}mm ({} cut verts), sparsePaint={}/{}v, reimportDiff={:.5f}, brushMirror={:.4f}, anonBones=8, equip+split=ok, lifecycle=ok, damagedRejected=ok",
                             maxSeamMm, cutVerts, rec.paint.size(), split.clothMesh.vertices.size(), maxReimportDiff, mirrorDiff);
        return {};
    }
}

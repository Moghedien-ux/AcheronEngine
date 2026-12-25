// =====================================================================================
// Editor Retargeting Panel (Asset Inspector section "Retarget"),
// CLI `--retarget <file.gltf> <target skeleton path>`.
// Kept in its own translation unit to minimize edits to shared editor files.
// =====================================================================================
#include "EditorApp.h"
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/CreatureGenerator.h>
#include <algorithm>
#include <filesystem>
#include <format>

namespace acheron::editor
{
    using namespace acheron::world;
    using ui::rgba;

    namespace
    {
        struct RetargetUiState
        {
            u64 activeClipId{ 0 };
            u64 sourceSkelId{ 0 };
            u64 targetSkelId{ 0 };
            anim::BoneMap sourceMap{};
            anim::BoneMap targetMap{};
            bool footIk{ true };
            bool lockPlantedFeet{ true };
            bool clampFeetToGround{ true };
            bool preserveHandDistance{ false };
            bool showFingers{ false };
            anim::RetargetReport lastReport{};
            bool hasReport{ false };
            std::string lastWrittenPath;

            // Live preview on a scene entity
            EntityId lastSkinnedEntity{ ecs::kNullEntity };
            EntityId previewEntity{ ecs::kNullEntity };
            u64 previewClipId{ 0 };
            bool previewActive{ false };
            struct SavedSlot { EntityId entity{ ecs::kNullEntity }; u64 clipId{ 0 }; bool useGraph{ false }; bool playing{ false }; f32 time{ 0.0f }; };
            std::vector<SavedSlot> savedSlots;
        };

        RetargetUiState& uiState()
        {
            static RetargetUiState s;
            return s;
        }

        // Collects all SkinnedMeshComponent entities belonging to `root` (self + direct children).
        std::vector<EntityId> skinnedEntitiesOf(Scene& scene, EntityId root)
        {
            std::vector<EntityId> out;
            if (!scene.isValid(root)) return out;
            if (scene.registry().has<SkinnedMeshComponent>(root)) out.push_back(root);
            for (EntityId c : scene.childrenOf(root))
                if (scene.registry().has<SkinnedMeshComponent>(c)) out.push_back(c);
            return out;
        }

        EntityId findPreviewTarget(Scene& scene, EntityId selected, EntityId lastSkinned, u64 targetSkelId)
        {
            if (scene.isValid(selected) && !skinnedEntitiesOf(scene, selected).empty()) return selected;
            if (scene.isValid(lastSkinned) && !skinnedEntitiesOf(scene, lastSkinned).empty()) return lastSkinned;
            EntityId fallback = ecs::kNullEntity;
            scene.registry().each<SkinnedMeshComponent>([&](EntityId e, SkinnedMeshComponent& sk) {
                if (sk.skeleton.id == targetSkelId && fallback == ecs::kNullEntity) fallback = e;
            });
            if (fallback == ecs::kNullEntity)
            {
                scene.registry().each<SkinnedMeshComponent>([&](EntityId e, SkinnedMeshComponent&) {
                    if (fallback == ecs::kNullEntity) fallback = e;
                });
            }
            return fallback;
        }

        void stopRetargetPreview(Scene& scene, RetargetUiState& st)
        {
            if (!st.previewActive) return;
            for (const auto& sv : st.savedSlots)
            {
                if (!scene.isValid(sv.entity)) continue;
                if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(sv.entity))
                {
                    sk->clip.id      = sv.clipId;
                    sk->useAnimGraph = sv.useGraph;
                    sk->playing      = sv.playing;
                    sk->animTime     = sv.time;
                }
            }
            st.savedSlots.clear();
            st.previewActive = false;
            st.previewEntity = ecs::kNullEntity;
        }
    }

    // =================================================================================
    // Asset Inspector section "Retarget" for AnimClip assets
    // =================================================================================
    void EditorApp::drawClipRetargetSection(u64 clipId)
    {
        const content::AnimClipAsset* clip = m_assets->animClip(clipId);
        if (!clip) return;

        RetargetUiState& st = uiState();
        if (m_scene.isValid(m_selected) && !skinnedEntitiesOf(m_scene, m_selected).empty())
            st.lastSkinnedEntity = m_selected;

        if (!m_ui.collapsingHeader("Retarget##retargetSec", true)) return;

        // Ensure built-in skeletons are available to target.
        const u64 creatureSkelId = content::AssetDatabase::idFromPath(world::kCreatureSkeleton);
        if (!m_assets->skeleton(creatureSkelId)) (void)world::loadBuiltinCreature(*m_assets, creatureSkelId);
        const auto& allSkels = m_assets->skeletons();
        if (allSkels.empty())
        {
            m_ui.textDim("No skeletons loaded in the project.");
            return;
        }

        // Re-initialize source/target maps when selecting a new clip.
        if (st.activeClipId != clipId)
        {
            stopRetargetPreview(m_scene, st);
            st.activeClipId = clipId;
            st.hasReport    = false;
            st.lastWrittenPath.clear();
            st.sourceSkelId = anim::findBestSkeletonForClip(*m_assets, *clip);
            if (st.sourceSkelId == 0) st.sourceSkelId = allSkels.front();
            st.targetSkelId = m_assets->skeleton(creatureSkelId) ? creatureSkelId : allSkels.front();
            if (const auto* s = m_assets->skeleton(st.sourceSkelId)) st.sourceMap = anim::suggestBoneMap(*s);
            if (const auto* t = m_assets->skeleton(st.targetSkelId)) st.targetMap = anim::suggestBoneMap(*t);
        }

        // Build skeleton combo list.
        std::vector<std::string> skelNames;
        skelNames.reserve(allSkels.size());
        i32 srcIdx = 0, dstIdx = 0;
        for (usize i = 0; i < allSkels.size(); ++i)
        {
            skelNames.push_back(m_assets->nameOf(allSkels[i]));
            if (allSkels[i] == st.sourceSkelId) srcIdx = static_cast<i32>(i);
            if (allSkels[i] == st.targetSkelId) dstIdx = static_cast<i32>(i);
        }

        if (m_ui.combo("Source Skeleton##rtSrc", srcIdx, skelNames))
        {
            st.sourceSkelId = allSkels[static_cast<usize>(srcIdx)];
            if (const auto* s = m_assets->skeleton(st.sourceSkelId)) st.sourceMap = anim::suggestBoneMap(*s);
            st.hasReport = false;
        }
        if (m_ui.combo("Target Skeleton##rtDst", dstIdx, skelNames))
        {
            st.targetSkelId = allSkels[static_cast<usize>(dstIdx)];
            if (const auto* t = m_assets->skeleton(st.targetSkelId)) st.targetMap = anim::suggestBoneMap(*t);
            st.hasReport = false;
        }

        const content::SkeletonAsset* srcSkel = m_assets->skeleton(st.sourceSkelId);
        const content::SkeletonAsset* dstSkel = m_assets->skeleton(st.targetSkelId);
        if (!srcSkel || !dstSkel) return;

        // Retargeting options
        m_ui.checkbox("Foot IK & Grounding##rtFik", st.footIk);
        m_ui.tooltip("Two-bone leg IK toward the scaled source foot path, with height+speed contact detection and ground clamping.");
        if (st.footIk)
        {
            m_ui.checkbox("Lock Planted Feet##rtLock", st.lockPlantedFeet);
            m_ui.checkbox("Clamp Above Ground##rtClamp", st.clampFeetToGround);
        }
        m_ui.checkbox("Preserve Hand Distance##rtHand", st.preserveHandDistance);
        m_ui.tooltip("Applies two-bone arm IK so both hands keep their scaled separation (for two-handed props/weapons).");

        // Auto-suggest & .achbonemap save buttons
        const f32 halfW = (m_ui.availableWidth() - m_ui.style().itemSpacing) * 0.5f;
        if (m_ui.button("Auto-Suggest##rtAuto", { halfW, 0 }))
        {
            st.sourceMap = anim::suggestBoneMap(*srcSkel);
            st.targetMap = anim::suggestBoneMap(*dstSkel);
            notify(std::format("Suggested {} source / {} target bones", st.sourceMap.mappedCount(), st.targetMap.mappedCount()));
        }
        m_ui.sameLine();
        if (m_ui.button("Save Bone Map##rtSaveMap", { halfW, 0 }))
        {
            std::string safe = srcSkel->name;
            for (char& c : safe) if (c == '/' || c == '\\' || c == ':' || c == ' ') c = '_';
            const std::string disk = m_assets->contentRoot() + "Content/Rigs/" + safe + ".achbonemap";
            if (st.sourceMap.saveFile(disk)) notify("Saved bone map: " + disk);
            else notify("Failed to save bone map: " + disk);
        }
        m_ui.tooltip("Writes the source skeleton bone map as JSON to Content/Rigs/<name>.achbonemap.");

        // Mapping summary & missing parts report
        m_ui.textf("Mapped: {} src ({:.0f}%) -> {} dst ({:.0f}%)",
            st.sourceMap.mappedCount(), st.sourceMap.averageConfidence() * 100.0f,
            st.targetMap.mappedCount(), st.targetMap.averageConfidence() * 100.0f);
        if (!st.sourceMap.missingCore.empty() || !st.targetMap.missingCore.empty())
        {
            std::string miss = "Missing: ";
            bool first = true;
            for (anim::HumanoidBone b : st.sourceMap.missingCore)
            {
                if (!first) miss += ", ";
                miss += std::string("src:") + anim::humanoidBoneName(b);
                first = false;
            }
            for (anim::HumanoidBone b : st.targetMap.missingCore)
            {
                if (!first) miss += ", ";
                miss += std::string("dst:") + anim::humanoidBoneName(b);
                first = false;
            }
            m_ui.textWrapped(miss, rgba(245, 190, 90));
        }

        // Editable bone map list (Part -> Source bone / Target bone / Confidence)
        m_ui.checkbox("Show Finger Bones##rtFing", st.showFingers);
        std::vector<std::string> srcBoneList, dstBoneList;
        srcBoneList.reserve(srcSkel->bones.size() + 1);
        srcBoneList.emplace_back("(none)");
        for (const auto& b : srcSkel->bones) srcBoneList.push_back(b.name);
        dstBoneList.reserve(dstSkel->bones.size() + 1);
        dstBoneList.emplace_back("(none)");
        for (const auto& b : dstSkel->bones) dstBoneList.push_back(b.name);

        if (m_ui.beginChild("##retargetMapList", { 0, 210.0f * m_ui.style().scale }, true))
        {
            for (usize i = 0; i < anim::kHumanoidBoneCount; ++i)
            {
                const auto role = static_cast<anim::HumanoidBone>(i);
                if (!st.showFingers && anim::isFingerBone(role)) continue;
                const anim::BoneMapEntry& se = st.sourceMap.at(role);
                const anim::BoneMapEntry& de = st.targetMap.at(role);
                const f32 conf = (se.valid() && de.valid()) ? (std::min)(se.confidence, de.confidence) : 0.0f;
                const u32 confCol = conf >= 0.80f ? rgba(110, 235, 140) : (conf >= 0.50f ? rgba(245, 200, 90) : rgba(160, 160, 170));

                m_ui.pushId(static_cast<u64>(i));
                m_ui.text(std::format("{}  [{:.0f}% {}]", anim::humanoidBoneName(role), conf * 100.0f, anim::boneMapMethodName(se.method)), confCol);
                i32 sSel = se.boneIndex >= 0 ? (se.boneIndex + 1) : 0;
                if (m_ui.combo("Src##s", sSel, srcBoneList))
                {
                    if (sSel == 0) st.sourceMap.clearBone(role);
                    else st.sourceMap.setManual(role, *srcSkel, sSel - 1);
                }
                i32 dSel = de.boneIndex >= 0 ? (de.boneIndex + 1) : 0;
                if (m_ui.combo("Dst##d", dSel, dstBoneList))
                {
                    if (dSel == 0) st.targetMap.clearBone(role);
                    else st.targetMap.setManual(role, *dstSkel, dSel - 1);
                }
                m_ui.popId();
            }
        }
        m_ui.endChild();

        auto makeOptions = [&]() {
            anim::RetargetOptions o{};
            o.footIk               = st.footIk;
            o.lockPlantedFeet      = st.lockPlantedFeet;
            o.clampFeetToGround    = st.clampFeetToGround;
            o.preserveHandDistance = st.preserveHandDistance;
            o.compressOutput       = true;
            o.outputClipName       = std::format("{}_{}", clip->name, dstSkel->name);
            return o;
        };

        m_ui.spacing();
        // Preview on target entity
        if (!st.previewActive)
        {
            if (m_ui.button("Preview on Target Entity##rtPrev", { m_ui.availableWidth(), 0 }))
            {
                const EntityId targetEnt = findPreviewTarget(m_scene, m_selected, st.lastSkinnedEntity, st.targetSkelId);
                if (!m_scene.isValid(targetEnt))
                {
                    notify("No skinned entity in the scene to preview on.");
                }
                else
                {
                    content::AnimClipAsset outClip{};
                    anim::RetargetReport rep{};
                    if (anim::retargetClip(*srcSkel, st.sourceMap, *clip, *dstSkel, st.targetMap, makeOptions(), outClip, &rep))
                    {
                        static u32 s_prevCounter = 0;
                        st.previewClipId = m_assets->addAnimClip(std::format("preview://retarget_{}", ++s_prevCounter), std::move(outClip));
                        st.savedSlots.clear();
                        for (EntityId pe : skinnedEntitiesOf(m_scene, targetEnt))
                        {
                            auto& sk = m_scene.registry().get<SkinnedMeshComponent>(pe);
                            st.savedSlots.push_back({ pe, sk.clip.id, sk.useAnimGraph, sk.playing, sk.animTime });
                            sk.clip.id      = st.previewClipId;
                            sk.useAnimGraph = false;
                            sk.playing      = true;
                            sk.animTime     = 0.0f;
                        }
                        st.previewEntity = targetEnt;
                        st.previewActive = true;
                        st.lastReport    = rep;
                        st.hasReport     = true;
                        notify(std::format("Previewing retargeted clip on '{}'", m_scene.name(targetEnt)));
                    }
                    else
                    {
                        notify("Retarget preview failed: " + rep.error);
                    }
                }
            }
        }
        else
        {
            if (m_ui.button("Stop Preview##rtStopPrev", { m_ui.availableWidth(), 0 }))
            {
                stopRetargetPreview(m_scene, st);
                notify("Stopped retarget preview");
            }
        }

        // Write retargeted .achanim to Content/Animations/
        if (m_ui.button("Retarget & Write .achanim##rtWrite", { m_ui.availableWidth(), 0 }))
        {
            content::AnimClipAsset outClip{};
            anim::RetargetReport rep{};
            if (anim::retargetClip(*srcSkel, st.sourceMap, *clip, *dstSkel, st.targetMap, makeOptions(), outClip, &rep))
            {
                const std::string dir = m_assets->contentRoot() + "Content/Animations";
                const std::string diskPath = anim::makeUniqueClipFilePath(dir, outClip.name);
                if (anim::saveAnimClipFile(diskPath, outClip))
                {
                    const std::string relPath = (!m_assets->contentRoot().empty() && diskPath.starts_with(m_assets->contentRoot()))
                        ? diskPath.substr(m_assets->contentRoot().size())
                        : diskPath;
                    (void)m_assets->addAnimClip(relPath, std::move(outClip));
                    st.lastReport      = rep;
                    st.hasReport       = true;
                    st.lastWrittenPath = relPath;
                    notify(std::format("Wrote {} (slide {:.2f} cm/step)", relPath, rep.afterCorrection.meanSlideMetersPerStep * 100.0f));
                }
                else
                {
                    notify("Failed to write " + diskPath);
                }
            }
            else
            {
                notify("Retarget failed: " + rep.error);
            }
        }

        if (st.hasReport && st.lastReport.ok)
        {
            m_ui.spacing();
            const auto& r = st.lastReport;
            m_ui.textf("Scale Ratio  {:.3f} (leg {:.2f} -> {:.2f} m)", r.scaleRatio, r.sourceLegLength, r.targetLegLength);
            m_ui.textf("Foot Slide   {:.2f} -> {:.2f} cm/step",
                r.beforeCorrection.meanSlideMetersPerStep * 100.0f,
                r.afterCorrection.meanSlideMetersPerStep * 100.0f);
            if (r.groundSpeed > 0.0f) m_ui.textf("Walks in place: move the character at {:.2f} m/s", r.groundSpeed);
            m_ui.textf("Penetration  {:.2f} -> {:.2f} mm",
                r.beforeCorrection.maxPenetrationMeters * 1000.0f,
                r.afterCorrection.maxPenetrationMeters * 1000.0f);
            if (!st.lastWrittenPath.empty()) m_ui.textDim("Saved: " + st.lastWrittenPath);
        }
    }

    // =================================================================================
    // CLI: --retarget <file.gltf> <target skeleton path>
    // =================================================================================
    void EditorApp::runRetargetCli()
    {
        const std::string& gltfPath   = m_options.retargetGltf;
        const std::string& targetPath = m_options.retargetTarget;

        // Resolve target skeleton (supporting built-in names/paths or external glTFs).
        const u64 creatureId = content::AssetDatabase::idFromPath(world::kCreatureSkeleton);
        const u64 mannequinId = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
        u64 dstSkelId = 0;

        if (targetPath == world::kCreatureSkeleton || targetPath == "creature" || targetPath == "hero")
        {
            if (!m_assets->skeleton(creatureId)) (void)world::loadBuiltinCreature(*m_assets, creatureId);
            dstSkelId = creatureId;
        }
        else if (targetPath == "builtin://skeleton/mannequin" || targetPath == "mannequin")
        {
            if (!m_assets->skeleton(mannequinId)) (void)anim::registerBuiltinCharacter(*m_assets);
            dstSkelId = mannequinId;
        }
        else
        {
            dstSkelId = m_assets->resolve(targetPath, reflect::AssetKind::Skeleton);
            if (!dstSkelId && (targetPath.ends_with(".gltf") || targetPath.ends_with(".glb")))
            {
                const content::ImportedScene ts = m_assets->importGltf(targetPath);
                if (ts.ok && !ts.skeletons.empty()) dstSkelId = ts.skeletons.front();
            }
        }

        const content::SkeletonAsset* dstSkel = m_assets->skeleton(dstSkelId);
        if (!dstSkel)
        {
            ACH_LOG_ERROR("Retarget", "RETARGET_ERROR: target skeleton '{}' not found", targetPath);
            return;
        }

        content::ImportedScene imp{};
        if (gltfPath == "sample")
        {
            const std::filesystem::path tmpGltf = std::filesystem::temp_directory_path() / "acheron_t22_5_cli_source.gltf";
            if (!anim::writeSampleRetargetSourceGltf(tmpGltf.string()))
            {
                ACH_LOG_ERROR("Retarget", "RETARGET_ERROR: failed to synthesize sample glTF");
                return;
            }
            imp = m_assets->importGltf(tmpGltf.string());
            std::error_code ecRm;
            std::filesystem::remove(tmpGltf, ecRm);
        }
        else
        {
            imp = m_assets->importGltf(gltfPath);
        }
        if (!imp.ok)
        {
            ACH_LOG_ERROR("Retarget", "RETARGET_ERROR: failed to import '{}': {}", gltfPath, imp.error);
            return;
        }
        if (imp.animClips.empty())
        {
            ACH_LOG_ERROR("Retarget", "RETARGET_ERROR: '{}' contains no animation clips", gltfPath);
            return;
        }

        const anim::BoneMap dstMap = anim::suggestBoneMap(*dstSkel);
        ACH_LOG_INFO("Retarget", "=== Retarget Report: '{}' -> '{}' ({} target bones) ===", gltfPath, dstSkel->name, dstSkel->bones.size());

        u64 firstRetargetedClip = 0;
        for (usize ci = 0; ci < imp.animClips.size(); ++ci)
        {
            const content::AnimClipAsset* srcClip = m_assets->animClip(imp.animClips[ci]);
            if (!srcClip) continue;
            const u64 srcSkelId = (ci < imp.clipSkeletons.size() && imp.clipSkeletons[ci] != 0)
                ? imp.clipSkeletons[ci]
                : anim::findBestSkeletonForClip(*m_assets, *srcClip);
            const content::SkeletonAsset* srcSkel = m_assets->skeleton(srcSkelId);
            if (!srcSkel)
            {
                ACH_LOG_WARN("Retarget", "Clip '{}' has no matching source skeleton; skipped", srcClip->name);
                continue;
            }

            const anim::BoneMap srcMap = anim::suggestBoneMap(*srcSkel);
            anim::RetargetOptions opt{};
            opt.footIk            = true;
            opt.lockPlantedFeet   = true;
            opt.clampFeetToGround = true;
            opt.compressOutput    = true;
            opt.outputClipName    = std::format("{}_{}", srcClip->name, dstSkel->name);

            content::AnimClipAsset outClip{};
            anim::RetargetReport rep{};
            if (!anim::retargetClip(*srcSkel, srcMap, *srcClip, *dstSkel, dstMap, opt, outClip, &rep) || !rep.ok)
            {
                ACH_LOG_ERROR("Retarget", "Clip '{}' retarget failed: {}", srcClip->name, rep.error);
                continue;
            }

            std::string missingStr = "none";
            if (!rep.sourceMissing.empty() || !rep.targetMissing.empty())
            {
                missingStr.clear();
                for (anim::HumanoidBone b : rep.sourceMissing) missingStr += std::string("src:") + anim::humanoidBoneName(b) + " ";
                for (anim::HumanoidBone b : rep.targetMissing) missingStr += std::string("dst:") + anim::humanoidBoneName(b) + " ";
            }

            ACH_LOG_INFO("Retarget",
                "Clip '{}' ({:.2f} s @ {:.0f} fps): src='{}' ({} bones, conf {:.0f}%) -> dst='{}' ({} pairs, scale {:.3f}), missing=[{}]",
                srcClip->name, outClip.duration, outClip.frameRate,
                srcSkel->name, srcSkel->bones.size(), rep.sourceAverageConfidence * 100.0f,
                dstSkel->name, rep.mappedBonePairs, rep.scaleRatio, missingStr);
            ACH_LOG_INFO("Retarget",
                "  Foot slide: {:.2f} -> {:.2f} cm/step (max {:.2f} -> {:.2f} cm/step, {} steps); Ground penetration: {:.2f} -> {:.2f} mm; Compressed: {} -> {} B ({:.1f}x, max err {:.3f} mm)",
                rep.beforeCorrection.meanSlideMetersPerStep * 100.0f, rep.afterCorrection.meanSlideMetersPerStep * 100.0f,
                rep.beforeCorrection.maxSlideMetersPerStep * 100.0f, rep.afterCorrection.maxSlideMetersPerStep * 100.0f,
                rep.afterCorrection.plantedStepCount,
                rep.beforeCorrection.maxPenetrationMeters * 1000.0f, rep.afterCorrection.maxPenetrationMeters * 1000.0f,
                rep.compression.uncompressedBytes, rep.compression.compressedBytes,
                rep.compression.ratio, rep.compression.maxErrorMeters * 1000.0f);

            const u64 outId = m_assets->addAnimClip(std::format("cli://retarget/{}_{}", ci, outClip.name), std::move(outClip));
            if (!firstRetargetedClip) firstRetargetedClip = outId;
        }

        // Put the target character into the scene playing the first retargeted clip so --frames renders it.
        if (firstRetargetedClip && dstSkelId == creatureId)
        {
            const EntityId hero = world::spawnCreature(m_scene, *m_assets, { 0.0f, 0.0f, 0.0f }, 0.0f, false, false);
            for (EntityId c : skinnedEntitiesOf(m_scene, hero))
            {
                auto& sk = m_scene.registry().get<SkinnedMeshComponent>(c);
                sk.clip.id      = firstRetargetedClip;
                sk.useAnimGraph = false;
                sk.playing      = true;
            }
            m_scene.updateTransforms();
        }
    }

    // =================================================================================
    // =================================================================================
}

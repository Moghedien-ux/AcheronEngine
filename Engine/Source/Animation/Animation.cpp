#include <Acheron/Animation/Animation.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace acheron
{
    i32 Skeleton::findBone(const std::string& boneName) const noexcept
    {
        for (usize i = 0; i < bones.size(); ++i)
        {
            if (bones[i].name == boneName) return static_cast<i32>(i);
        }
        return -1;
    }

    void Skeleton::computeBindPoseMatrices()
    {
        const usize n = bones.size();
        std::vector<Mat4> globalBind(n, Mat4::identity());
        std::vector<u8> state(n, 0); // 0=unvisited, 1=visiting, 2=done

        auto evalBind = [&](auto& self, usize idx) -> void
        {
            if (state[idx] == 2) return;
            if (state[idx] == 1)
            {
                state[idx] = 2;
                globalBind[idx] = Mat4::trs(bones[idx].restPosition, bones[idx].restRotation, bones[idx].restScale);
                return;
            }
            state[idx] = 1;
            const Mat4 local = Mat4::trs(bones[idx].restPosition, bones[idx].restRotation, bones[idx].restScale);
            const i32 p = bones[idx].parentIndex;
            if (p >= 0 && static_cast<usize>(p) < n)
            {
                self(self, static_cast<usize>(p));
                globalBind[idx] = local * globalBind[static_cast<usize>(p)];
            }
            else
            {
                globalBind[idx] = local;
            }
            state[idx] = 2;
        };

        for (usize i = 0; i < n; ++i)
        {
            evalBind(evalBind, i);
            bones[i].inverseBindMatrix = globalBind[i].inverse();
        }
    }

    Vec3 BoneTrack::samplePosition(f32 t, const Vec3& fallback) const noexcept
    {
        if (positions.empty()) return fallback;
        if (positions.size() == 1 || t <= positions.front().time) return positions.front().value;
        if (t >= positions.back().time) return positions.back().value;

        for (usize i = 0; i + 1 < positions.size(); ++i)
        {
            if (t >= positions[i].time && t <= positions[i + 1].time)
            {
                const f32 span = (std::max)(1e-5f, positions[i + 1].time - positions[i].time);
                const f32 u = std::clamp((t - positions[i].time) / span, 0.0f, 1.0f);
                return Vec3::lerp(positions[i].value, positions[i + 1].value, u);
            }
        }
        return positions.back().value;
    }

    Quat BoneTrack::sampleRotation(f32 t, const Quat& fallback) const noexcept
    {
        if (rotations.empty()) return fallback;
        if (rotations.size() == 1 || t <= rotations.front().time) return rotations.front().value;
        if (t >= rotations.back().time) return rotations.back().value;

        for (usize i = 0; i + 1 < rotations.size(); ++i)
        {
            if (t >= rotations[i].time && t <= rotations[i + 1].time)
            {
                const f32 span = (std::max)(1e-5f, rotations[i + 1].time - rotations[i].time);
                const f32 u = std::clamp((t - rotations[i].time) / span, 0.0f, 1.0f);
                return Quat::slerp(rotations[i].value, rotations[i + 1].value, u);
            }
        }
        return rotations.back().value;
    }

    Vec3 BoneTrack::sampleScale(f32 t, const Vec3& fallback) const noexcept
    {
        if (scales.empty()) return fallback;
        if (scales.size() == 1 || t <= scales.front().time) return scales.front().value;
        if (t >= scales.back().time) return scales.back().value;

        for (usize i = 0; i + 1 < scales.size(); ++i)
        {
            if (t >= scales[i].time && t <= scales[i + 1].time)
            {
                const f32 span = (std::max)(1e-5f, scales[i + 1].time - scales[i].time);
                const f32 u = std::clamp((t - scales[i].time) / span, 0.0f, 1.0f);
                return Vec3::lerp(scales[i].value, scales[i + 1].value, u);
            }
        }
        return scales.back().value;
    }

    void MotionEvaluator::evaluatePose(
        const Skeleton& skeleton,
        const AnimationClip* clip,
        f32 time,
        std::vector<BonePose>& outLocalPoses)
    {
        outLocalPoses.resize(skeleton.bones.size());
        for (usize i = 0; i < skeleton.bones.size(); ++i)
        {
            outLocalPoses[i] = { skeleton.bones[i].restPosition, skeleton.bones[i].restRotation, skeleton.bones[i].restScale };
        }
        if (!clip || clip->duration <= 1e-5f) return;

        f32 sampleT = time;
        if (clip->looping)
        {
            sampleT = std::fmod(time, clip->duration);
            if (sampleT < 0.0f) sampleT += clip->duration;
        }
        else
        {
            sampleT = std::clamp(time, 0.0f, clip->duration);
        }

        for (const auto& track : clip->tracks)
        {
            if (track.boneIndex >= outLocalPoses.size()) continue;
            auto& p = outLocalPoses[track.boneIndex];
            p.position = track.samplePosition(sampleT, p.position);
            p.rotation = track.sampleRotation(sampleT, p.rotation);
            p.scale    = track.sampleScale(sampleT, p.scale);
        }
    }

    void MotionEvaluator::blendPoses(
        const std::vector<BonePose>& poseA,
        const std::vector<BonePose>& poseB,
        f32 alpha,
        std::vector<BonePose>& outBlended)
    {
        const usize n = (std::min)(poseA.size(), poseB.size());
        outBlended.resize(n);
        const f32 t = std::clamp(alpha, 0.0f, 1.0f);
        for (usize i = 0; i < n; ++i)
        {
            outBlended[i].position = Vec3::lerp(poseA[i].position, poseB[i].position, t);
            outBlended[i].rotation = Quat::slerp(poseA[i].rotation, poseB[i].rotation, t);
            outBlended[i].scale    = Vec3::lerp(poseA[i].scale, poseB[i].scale, t);
        }
    }

    void MotionEvaluator::computeSkinningPalette(
        const Skeleton& skeleton,
        const std::vector<BonePose>& localPoses,
        std::array<Mat4, kMaxBones>& outSkinMatrices,
        std::vector<Vec3>* outBoneWorldPositions)
    {
        for (auto& m : outSkinMatrices) m = Mat4::identity();
        const usize count = (std::min)(skeleton.bones.size(), static_cast<usize>(kMaxBones));
        if (count == 0) return;

        std::vector<Mat4> globalPose(count, Mat4::identity());
        std::vector<u8> state(count, 0);
        if (outBoneWorldPositions) outBoneWorldPositions->resize(count);

        auto evalPose = [&](auto& self, usize idx) -> void
        {
            if (state[idx] == 2) return;
            const BonePose& lp = (idx < localPoses.size())
                ? localPoses[idx]
                : BonePose{ skeleton.bones[idx].restPosition, skeleton.bones[idx].restRotation, skeleton.bones[idx].restScale };
            const Mat4 local = Mat4::trs(lp.position, lp.rotation, lp.scale);
            if (state[idx] == 1)
            {
                state[idx] = 2;
                globalPose[idx] = local;
                return;
            }
            state[idx] = 1;
            const i32 parent = skeleton.bones[idx].parentIndex;
            if (parent >= 0 && static_cast<usize>(parent) < count)
            {
                self(self, static_cast<usize>(parent));
                globalPose[idx] = local * globalPose[static_cast<usize>(parent)];
            }
            else
            {
                globalPose[idx] = local;
            }
            state[idx] = 2;
        };

        for (usize i = 0; i < count; ++i)
        {
            evalPose(evalPose, i);
            outSkinMatrices[i] = skeleton.bones[i].inverseBindMatrix * globalPose[i];
            if (outBoneWorldPositions)
            {
                (*outBoneWorldPositions)[i] = globalPose[i].transformPoint(Vec3::zero());
            }
        }
    }

    namespace
    {
        Quat quatFromTo(const Vec3& fromDir, const Vec3& toDir) noexcept
        {
            const Vec3 a = fromDir.normalized();
            const Vec3 b = toDir.normalized();
            const f32 d = std::clamp(Vec3::dot(a, b), -1.0f, 1.0f);
            if (d > 0.9999f) return Quat::identity();
            if (d < -0.9999f)
            {
                Vec3 ortho = (std::abs(a.x) < 0.9f) ? Vec3::unitX() : Vec3::unitZ();
                return Quat::fromAxisAngle(Vec3::cross(a, ortho).normalized(), kPi);
            }
            const Vec3 axis = Vec3::cross(a, b).normalized();
            return Quat::fromAxisAngle(axis, std::acos(d));
        }

        void computeGlobalTransforms(
            const Skeleton& skel,
            const std::vector<BonePose>& localPoses,
            std::vector<Mat4>& outGlobal,
            std::vector<Quat>& outGlobalRot)
        {
            const usize n = skel.bones.size();
            outGlobal.resize(n, Mat4::identity());
            outGlobalRot.resize(n, Quat::identity());
            std::vector<u8> state(n, 0);

            auto eval = [&](auto& self, usize i) -> void
            {
                if (state[i] == 2) return;
                const Mat4 loc = Mat4::trs(localPoses[i].position, localPoses[i].rotation, localPoses[i].scale);
                if (state[i] == 1)
                {
                    state[i] = 2;
                    outGlobal[i] = loc;
                    outGlobalRot[i] = localPoses[i].rotation.normalized();
                    return;
                }
                state[i] = 1;
                const i32 p = skel.bones[i].parentIndex;
                if (p >= 0 && static_cast<usize>(p) < n)
                {
                    self(self, static_cast<usize>(p));
                    outGlobal[i]    = loc * outGlobal[static_cast<usize>(p)];
                    outGlobalRot[i] = (outGlobalRot[static_cast<usize>(p)] * localPoses[i].rotation).normalized();
                }
                else
                {
                    outGlobal[i]    = loc;
                    outGlobalRot[i] = localPoses[i].rotation.normalized();
                }
                state[i] = 2;
            };

            for (usize i = 0; i < n; ++i)
            {
                eval(eval, i);
            }
        }
    }

    void MotionEvaluator::solveTwoBoneIK(
        const Skeleton& skeleton,
        std::vector<BonePose>& inOutLocalPoses,
        i32 upperBoneIdx,
        i32 lowerBoneIdx,
        i32 endBoneIdx,
        const Vec3& targetModelPos,
        const Vec3& poleHintModelDir,
        f32 weight)
    {
        if (weight <= 0.001f) return;
        const i32 n = static_cast<i32>(skeleton.bones.size());
        if (upperBoneIdx < 0 || lowerBoneIdx < 0 || endBoneIdx < 0 ||
            upperBoneIdx >= n || lowerBoneIdx >= n || endBoneIdx >= n)
        {
            return;
        }
        if (inOutLocalPoses.size() != skeleton.bones.size()) return;

        std::vector<Mat4> globals;
        std::vector<Quat> globalRots;
        computeGlobalTransforms(skeleton, inOutLocalPoses, globals, globalRots);

        const Vec3 posA = globals[upperBoneIdx].transformPoint(Vec3::zero());
        const Vec3 posB = globals[lowerBoneIdx].transformPoint(Vec3::zero());
        const Vec3 posC = globals[endBoneIdx].transformPoint(Vec3::zero());

        const Vec3 ab = posB - posA;
        const Vec3 bc = posC - posB;
        const f32 lenA = ab.length();
        const f32 lenB = bc.length();
        if (lenA < 1e-4f || lenB < 1e-4f) return;

        const Vec3 blendedTarget = Vec3::lerp(posC, targetModelPos, std::clamp(weight, 0.0f, 1.0f));
        Vec3 at = blendedTarget - posA;
        const f32 maxReach = (lenA + lenB) * 0.995f;
        const f32 minReach = std::abs(lenA - lenB) + 0.02f;
        const f32 dist = std::clamp(at.length(), minReach, maxReach);
        const Vec3 dirAT = (at.lengthSq() > 1e-6f) ? at.normalized() : Vec3{ 0.0f, -1.0f, 0.0f };

        // Law of cosines for bend plane
        const f32 cosAlpha = std::clamp((lenA * lenA + dist * dist - lenB * lenB) / (2.0f * lenA * dist), -1.0f, 1.0f);
        const f32 sinAlpha = std::sqrt((std::max)(0.0f, 1.0f - cosAlpha * cosAlpha));

        // Orthogonalize pole direction against dirAT
        Vec3 bendDir = poleHintModelDir - dirAT * Vec3::dot(poleHintModelDir, dirAT);
        if (bendDir.lengthSq() < 1e-6f)
        {
            bendDir = Vec3::cross(dirAT, Vec3::unitX());
            if (bendDir.lengthSq() < 1e-6f) bendDir = Vec3::cross(dirAT, Vec3::unitZ());
        }
        bendDir = bendDir.normalized();

        const Vec3 desiredB = posA + (dirAT * cosAlpha + bendDir * sinAlpha) * lenA;
        const Vec3 desiredUpperDir = (desiredB - posA).normalized();
        const Vec3 desiredLowerDir = (blendedTarget - desiredB).normalized();

        // Apply delta rotation to upper bone in model space, then convert to local
        const Quat upperDeltaModel = quatFromTo(ab, desiredUpperDir);
        const Quat upperParentGlobal = (skeleton.bones[upperBoneIdx].parentIndex >= 0)
            ? globalRots[static_cast<usize>(skeleton.bones[upperBoneIdx].parentIndex)]
            : Quat::identity();
        const Quat newUpperGlobal = (upperDeltaModel * globalRots[upperBoneIdx]).normalized();
        inOutLocalPoses[upperBoneIdx].rotation = (upperParentGlobal.conjugate() * newUpperGlobal).normalized();

        // Recompute lower bone's current direction after upper rotation
        const Vec3 rotatedBC = upperDeltaModel.rotate(bc);
        const Quat lowerDeltaModel = quatFromTo(rotatedBC, desiredLowerDir);
        const Quat newLowerGlobal = (lowerDeltaModel * upperDeltaModel * globalRots[lowerBoneIdx]).normalized();
        inOutLocalPoses[lowerBoneIdx].rotation = (newUpperGlobal.conjugate() * newLowerGlobal).normalized();
    }

    void MotionEvaluator::solveLookAtIK(
        const Skeleton& skeleton,
        std::vector<BonePose>& inOutLocalPoses,
        const Vec3& targetModelPos,
        f32 weight)
    {
        const f32 w = std::clamp(weight, 0.0f, 1.0f);
        if (w <= 0.001f || inOutLocalPoses.size() != skeleton.bones.size()) return;

        const i32 headIdx  = skeleton.findBone("Head");
        const i32 neckIdx  = skeleton.findBone("Neck");
        const i32 chestIdx = skeleton.findBone("Chest");
        if (headIdx < 0) return;

        std::vector<Mat4> globals;
        std::vector<Quat> globalRots;
        computeGlobalTransforms(skeleton, inOutLocalPoses, globals, globalRots);

        const Vec3 headPos = globals[static_cast<usize>(headIdx)].transformPoint(Vec3::zero());
        Vec3 toTarget = targetModelPos - headPos;
        if (toTarget.lengthSq() < 1e-5f) return;
        toTarget = toTarget.normalized();

        // Clamp horizontal yaw & vertical pitch within natural anatomical range (+/- 68 deg yaw, +/- 38 deg pitch)
        const f32 horizLen = std::sqrt(toTarget.x * toTarget.x + toTarget.z * toTarget.z);
        f32 yaw   = std::atan2(toTarget.x, (std::max)(0.05f, toTarget.z));
        f32 pitch = std::atan2(toTarget.y, (std::max)(0.05f, horizLen));
        yaw   = std::clamp(yaw,   -1.18f, 1.18f);
        pitch = std::clamp(pitch, -0.66f, 0.66f);

        auto applyLookBone = [&](i32 idx, f32 frac) {
            if (idx < 0 || static_cast<usize>(idx) >= inOutLocalPoses.size()) return;
            const Quat lookDelta = (Quat::fromAxisAngle(Vec3::unitY(), yaw * frac * w) *
                                    Quat::fromAxisAngle(Vec3::unitX(), -pitch * frac * w)).normalized();
            inOutLocalPoses[static_cast<usize>(idx)].rotation =
                (inOutLocalPoses[static_cast<usize>(idx)].rotation * lookDelta).normalized();
        };

        if (chestIdx >= 0) applyLookBone(chestIdx, 0.22f);
        if (neckIdx >= 0)  applyLookBone(neckIdx,  0.30f);
        applyLookBone(headIdx, (neckIdx >= 0) ? 0.55f : 0.72f);
    }

    void MotionMatchingDatabase::buildFromLocomotionClips(
        const Skeleton& skeleton,
        const std::vector<const AnimationClip*>& clips)
    {
        m_entries.clear();
        if (clips.empty()) return;

        std::vector<BonePose> pose;
        std::array<Mat4, kMaxBones> skin{};
        std::vector<Vec3> bonePos;

        for (const AnimationClip* clip : clips)
        {
            if (!clip || clip->name.empty()) continue;
            f32 clipSpeed = 0.0f;
            if (clip->name.find("Walk") != std::string::npos)      clipSpeed = 2.6f;
            else if (clip->name.find("Run") != std::string::npos)  clipSpeed = 6.2f;
            else if (clip->name.find("Dash") != std::string::npos) clipSpeed = 11.5f;

            const f32 dur = (std::max)(0.1f, clip->duration);
            const u32 samples = std::clamp<u32>(static_cast<u32>(dur / 0.12f) + 1u, 2u, 16u);
            for (u32 s = 0; s < samples; ++s)
            {
                const f32 t = (static_cast<f32>(s) / static_cast<f32>(samples)) * dur;
                MotionEvaluator::evaluatePose(skeleton, clip, t, pose);
                MotionEvaluator::computeSkinningPalette(skeleton, pose, skin, &bonePos);

                MotionFeaturePose fp{};
                fp.clipName    = clip->name;
                fp.time        = t;
                fp.speed       = clipSpeed;
                fp.velDirLocal = (clipSpeed > 0.1f) ? Vec3{ 0.0f, 0.0f, 1.0f } : Vec3{ 0.0f, 0.0f, 1.0f };
                fp.facingDir   = { 0.0f, 0.0f, 1.0f };
                m_entries.push_back(std::move(fp));
            }
        }
    }

    MotionMatchResult MotionMatchingDatabase::query(
        f32 desiredSpeed,
        const Vec3& desiredVelDirLocal,
        const std::string& currentClip) const noexcept
    {
        MotionMatchResult best{};
        if (m_entries.empty()) return best;

        const Vec3 vDir = (desiredVelDirLocal.lengthSq() > 1e-4f)
            ? desiredVelDirLocal.normalized()
            : Vec3{ 0.0f, 0.0f, 1.0f };

        for (const auto& entry : m_entries)
        {
            const f32 spdDiff = (entry.speed - desiredSpeed);
            const f32 dirDiff = (entry.velDirLocal - vDir).lengthSq();
            const f32 bias    = (!currentClip.empty() && entry.clipName == currentClip) ? -0.35f : 0.0f;
            const f32 cost    = spdDiff * spdDiff * 1.4f + dirDiff * 0.65f + bias;
            if (cost < best.cost)
            {
                best.found    = true;
                best.cost     = cost;
                best.clipName = entry.clipName;
                best.time     = entry.time;
            }
        }
        return best;
    }

    // =========================================================================
    // Sculpted Organic Multi-Material Skinned Mesh Builder
    // =========================================================================
    namespace
    {
        struct SkinInfluence
        {
            u32 b0{ 0 }, b1{ 0 };
            f32 w0{ 1.0f }, w1{ 0.0f };
        };

        struct LoftRing
        {
            Vec3 center{ 0.0f };
            Vec3 axisT{ 0.0f, 1.0f, 0.0f }; // Sweep direction
            Vec3 axisR{ 1.0f, 0.0f, 0.0f }; // Right (+X)
            Vec3 axisF{ 0.0f, 0.0f, 1.0f }; // Forward (+Z) — must satisfy cross(T, F) == R
            f32 rx{ 0.1f };
            f32 rzFront{ 0.1f };
            f32 rzBack{ 0.1f };
            f32 squircle{ 0.0f };           // 0 = smooth ellipse, >0 = sculpted beveled armor contour
            f32 ridgeAmp{ 0.0f };           // Optional sternum/armor crest ridge along front (+Z)
            f32 vCoord{ 0.0f };
            Vec4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
            SkinInfluence skin{};
        };

        struct SubMeshBucket
        {
            std::string name;
            std::string materialName;
            std::vector<Vertex> vertices;
            std::vector<u32> indices;
        };

        class SculptCharacterBuilder
        {
        public:
            u32 addBucket(std::string name, std::string materialName)
            {
                const u32 idx = static_cast<u32>(m_buckets.size());
                m_buckets.push_back(SubMeshBucket{ std::move(name), std::move(materialName), {}, {} });
                return idx;
            }

            static void setWeights(Vertex& v, const SkinInfluence& s) noexcept
            {
                const f32 sum = s.w0 + s.w1;
                const f32 inv = (sum > 1e-5f) ? (1.0f / sum) : 1.0f;
                v.boneIndices[0] = s.b0;
                v.boneIndices[1] = s.b1;
                v.boneIndices[2] = 0;
                v.boneIndices[3] = 0;
                v.boneWeights    = { s.w0 * inv, s.w1 * inv, 0.0f, 0.0f };
            }

            // Swept watertight organic tube (verified LH CW outward winding!)
            void addLoftedTube(u32 bucketIdx, const std::vector<LoftRing>& rings, u32 radialSegs, bool capStart = true, bool capEnd = true)
            {
                if (rings.size() < 2 || radialSegs < 6) return;
                auto& b = m_buckets[bucketIdx];
                const u32 baseV = static_cast<u32>(b.vertices.size());
                const u32 ringStride = radialSegs + 1;

                for (usize r = 0; r < rings.size(); ++r)
                {
                    const auto& ring = rings[r];
                    for (u32 j = 0; j <= radialSegs; ++j)
                    {
                        const f32 u = static_cast<f32>(j) / static_cast<f32>(radialSegs);
                        const f32 a = u * kTwoPi;
                        f32 ca = std::cos(a);
                        f32 sa = std::sin(a);

                        // Optional squircle shaping for sculpted armor silhouette
                        if (ring.squircle > 0.001f)
                        {
                            const f32 p = 1.0f - ring.squircle * 0.42f;
                            ca = (ca >= 0.0f ? 1.0f : -1.0f) * std::pow(std::abs(ca), p);
                            sa = (sa >= 0.0f ? 1.0f : -1.0f) * std::pow(std::abs(sa), p);
                        }

                        const f32 rz = (sa >= 0.0f) ? ring.rzFront : ring.rzBack;
                        f32 ridge = 0.0f;
                        if (ring.ridgeAmp > 0.0001f && sa > 0.25f)
                        {
                            ridge = ring.ridgeAmp * std::pow((sa - 0.25f) / 0.75f, 3.0f);
                        }

                        const Vec3 offset = ring.axisR * (ca * ring.rx) + ring.axisF * (sa * rz + ridge);
                        Vertex v{};
                        v.position = ring.center + offset;
                        v.normal   = offset.normalized();
                        v.texCoord = { u * 2.0f, ring.vCoord };
                        v.color    = ring.color;
                        setWeights(v, ring.skin);
                        b.vertices.push_back(v);
                    }
                }

                // Side quads (LH CW outward: cross(up, right) = outward)
                for (usize r = 0; r + 1 < rings.size(); ++r)
                {
                    for (u32 j = 0; j < radialSegs; ++j)
                    {
                        const u32 i00 = baseV + static_cast<u32>(r) * ringStride + j;
                        const u32 i10 = baseV + static_cast<u32>(r + 1) * ringStride + j;
                        const u32 i11 = i10 + 1;
                        const u32 i01 = i00 + 1;

                        b.indices.push_back(i00); b.indices.push_back(i10); b.indices.push_back(i11);
                        b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i01);
                    }
                }

                if (capStart)
                {
                    const auto& ring = rings.front();
                    const u32 cIdx = static_cast<u32>(b.vertices.size());
                    Vertex cv{};
                    cv.position = ring.center - ring.axisT * 0.008f;
                    cv.normal   = -ring.axisT;
                    cv.texCoord = { 0.5f, 0.0f };
                    cv.color    = ring.color;
                    setWeights(cv, ring.skin);
                    b.vertices.push_back(cv);

                    for (u32 j = 0; j < radialSegs; ++j)
                    {
                        b.indices.push_back(cIdx);
                        b.indices.push_back(baseV + j);
                        b.indices.push_back(baseV + j + 1);
                    }
                }

                if (capEnd)
                {
                    const auto& ring = rings.back();
                    const u32 cIdx = static_cast<u32>(b.vertices.size());
                    Vertex cv{};
                    cv.position = ring.center + ring.axisT * 0.008f;
                    cv.normal   = ring.axisT;
                    cv.texCoord = { 0.5f, 1.0f };
                    cv.color    = ring.color;
                    setWeights(cv, ring.skin);
                    b.vertices.push_back(cv);

                    const u32 lastRow = baseV + static_cast<u32>(rings.size() - 1) * ringStride;
                    for (u32 j = 0; j < radialSegs; ++j)
                    {
                        b.indices.push_back(cIdx);
                        b.indices.push_back(lastRow + j + 1);
                        b.indices.push_back(lastRow + j);
                    }
                }
            }

            // Sculpted curved ellipsoid / dome / armored shell (pauldrons, helmet, knee guards, boots)
            void addSculptedShell(
                u32 bucketIdx,
                const Vec3& center,
                const Vec3& radii,
                const Quat& orientation,
                f32 thetaStart, f32 thetaEnd,
                f32 phiStart, f32 phiEnd,
                u32 uSegs, u32 vSegs,
                f32 thickness,
                const Vec4& color,
                const SkinInfluence& skin,
                f32 ridgeStrength = 0.0f)
            {
                auto& b = m_buckets[bucketIdx];
                auto evalPt = [&](f32 u, f32 v, f32 radialScale) -> Vec3 {
                    const f32 phi   = phiStart + v * (phiEnd - phiStart);
                    const f32 theta = thetaStart + u * (thetaEnd - thetaStart);
                    const f32 sp = std::sin(phi);
                    const f32 cp = std::cos(phi);
                    f32 x = sp * std::cos(theta) * radii.x;
                    f32 y = cp * radii.y;
                    f32 z = sp * std::sin(theta) * radii.z;
                    if (ridgeStrength > 0.0001f)
                    {
                        const f32 centerMask = std::exp(-std::pow((u - 0.5f) * 5.0f, 2.0f));
                        y += ridgeStrength * centerMask * sp;
                        z += ridgeStrength * 0.5f * centerMask * sp;
                    }
                    return center + orientation.rotate(Vec3{ x, y, z } * radialScale);
                };

                const u32 stride = uSegs + 1;
                const u32 outerBase = static_cast<u32>(b.vertices.size());
                for (u32 iv = 0; iv <= vSegs; ++iv)
                {
                    const f32 vf = static_cast<f32>(iv) / static_cast<f32>(vSegs);
                    for (u32 iu = 0; iu <= uSegs; ++iu)
                    {
                        const f32 uf = static_cast<f32>(iu) / static_cast<f32>(uSegs);
                        Vertex v{};
                        v.position = evalPt(uf, vf, 1.0f);
                        v.texCoord = { uf, vf };
                        v.color    = color;
                        setWeights(v, skin);
                        b.vertices.push_back(v);
                    }
                }
                for (u32 iv = 0; iv < vSegs; ++iv)
                {
                    for (u32 iu = 0; iu < uSegs; ++iu)
                    {
                        const u32 i00 = outerBase + iv * stride + iu;
                        const u32 i10 = outerBase + (iv + 1) * stride + iu;
                        const u32 i11 = i10 + 1;
                        const u32 i01 = i00 + 1;
                        // phi goes 0 (top/+Y) -> pi (bottom/-Y), theta increases around +Y -> CW outward: i00, i01, i11
                        b.indices.push_back(i00); b.indices.push_back(i01); b.indices.push_back(i11);
                        b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i10);
                    }
                }

                if (thickness > 0.001f)
                {
                    const f32 innerScale = (std::max)(0.45f, 1.0f - thickness / (std::max)(0.02f, radii.x));
                    const u32 innerBase = static_cast<u32>(b.vertices.size());
                    for (u32 iv = 0; iv <= vSegs; ++iv)
                    {
                        const f32 vf = static_cast<f32>(iv) / static_cast<f32>(vSegs);
                        for (u32 iu = 0; iu <= uSegs; ++iu)
                        {
                            const f32 uf = static_cast<f32>(iu) / static_cast<f32>(uSegs);
                            Vertex v{};
                            v.position = evalPt(uf, vf, innerScale);
                            v.texCoord = { uf, vf };
                            v.color    = color * 0.78f;
                            v.color.w  = 1.0f;
                            setWeights(v, skin);
                            b.vertices.push_back(v);
                        }
                    }
                    // Inner reversed winding
                    for (u32 iv = 0; iv < vSegs; ++iv)
                    {
                        for (u32 iu = 0; iu < uSegs; ++iu)
                        {
                            const u32 i00 = innerBase + iv * stride + iu;
                            const u32 i10 = innerBase + (iv + 1) * stride + iu;
                            const u32 i11 = i10 + 1;
                            const u32 i01 = i00 + 1;
                            b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i01);
                            b.indices.push_back(i00); b.indices.push_back(i10); b.indices.push_back(i11);
                        }
                    }
                    // Stitch rim borders (v = vSegs bottom edge)
                    for (u32 iu = 0; iu < uSegs; ++iu)
                    {
                        const u32 o0 = outerBase + vSegs * stride + iu;
                        const u32 o1 = o0 + 1;
                        const u32 n0 = innerBase + vSegs * stride + iu;
                        const u32 n1 = n0 + 1;
                        b.indices.push_back(o0); b.indices.push_back(o1); b.indices.push_back(n1);
                        b.indices.push_back(o0); b.indices.push_back(n1); b.indices.push_back(n0);
                    }
                }
            }

            // Sculpted cloth ribbon (hero cape with gentle fluted wave folds & 2-sided thickness)
            void addSculptedCape(
                u32 bucketIdx,
                const Vec3& shoulderTop,
                f32 topWidth,
                f32 bottomWidth,
                f32 length,
                u32 cols,
                u32 rows,
                u32 bUpper, u32 bMid, u32 bLower,
                const Vec4& color)
            {
                auto& b = m_buckets[bucketIdx];
                const u32 stride = cols + 1;

                auto emitSide = [&](bool backFace) {
                    const u32 baseV = static_cast<u32>(b.vertices.size());
                    const f32 zOff = backFace ? -0.008f : 0.008f;
                    for (u32 r = 0; r <= rows; ++r)
                    {
                        const f32 vr = static_cast<f32>(r) / static_cast<f32>(rows);
                        const f32 width = topWidth + (bottomWidth - topWidth) * std::pow(vr, 0.85f);
                        const f32 y = shoulderTop.y - vr * length;
                        const f32 drapeBack = shoulderTop.z - 0.04f - vr * 0.14f - vr * vr * 0.07f;

                        SkinInfluence skin{};
                        if (vr < 0.45f)
                        {
                            const f32 t = vr / 0.45f;
                            skin = { bUpper, bMid, 1.0f - t, t };
                        }
                        else
                        {
                            const f32 t = (vr - 0.45f) / 0.55f;
                            skin = { bMid, bLower, 1.0f - t, t };
                        }

                        for (u32 c = 0; c <= cols; ++c)
                        {
                            const f32 uc = static_cast<f32>(c) / static_cast<f32>(cols);
                            const f32 sx = (uc - 0.5f) * 2.0f; // -1..+1
                            const f32 x = sx * (width * 0.5f);
                            // Flowing cloth pleats + shoulder wrap curve
                            const f32 wrapZ = std::cos(sx * 1.15f) * (1.0f - vr * 0.7f) * 0.055f;
                            const f32 pleatZ = std::sin(sx * kPi * 3.0f) * (0.012f + vr * 0.026f);

                            Vertex v{};
                            v.position = { x, y, drapeBack - wrapZ + pleatZ + zOff };
                            v.texCoord = { uc, vr };
                            const f32 shade = 1.0f - vr * 0.22f;
                            v.color    = { color.x * shade, color.y * shade, color.z * shade, 1.0f };
                            setWeights(v, skin);
                            b.vertices.push_back(v);
                        }
                    }

                    for (u32 r = 0; r < rows; ++r)
                    {
                        for (u32 c = 0; c < cols; ++c)
                        {
                            const u32 i00 = baseV + r * stride + c;
                            const u32 i10 = baseV + (r + 1) * stride + c;
                            const u32 i11 = i10 + 1;
                            const u32 i01 = i00 + 1;
                            if (backFace)
                            {
                                b.indices.push_back(i00); b.indices.push_back(i01); b.indices.push_back(i11);
                                b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i10);
                            }
                            else
                            {
                                b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i01);
                                b.indices.push_back(i00); b.indices.push_back(i10); b.indices.push_back(i11);
                            }
                        }
                    }
                };
                emitSide(true);
                emitSide(false);
            }

            // Sculpted beveled diamond-cross-section energy greatsword attached to hand bone
            void addSculptedBlade(u32 bladeBucket, u32 goldBucket, u32 glowBucket, const Vec3& gripOrigin, u32 handBone)
            {
                const SkinInfluence sk{ handBone, handBone, 1.0f, 0.0f };
                // Sword extends forward (+Z) and slightly down from right hand grip
                const Vec3 T = Vec3{ 0.0f, -0.14f, 0.99f }.normalized();
                const Vec3 R = Vec3{ 1.0f, 0.0f, 0.0f };
                const Vec3 F = Vec3::cross(R, T).normalized();

                // Wrapped Grip + Pommel
                {
                    std::vector<LoftRing> grip;
                    for (int i = 0; i <= 6; ++i)
                    {
                        const f32 t = static_cast<f32>(i) / 6.0f;
                        const f32 dist = -0.18f + t * 0.24f;
                        const f32 r = (i == 0) ? 0.028f : ((i == 6) ? 0.022f : 0.017f);
                        grip.push_back(LoftRing{ gripOrigin + T * dist, T, R, F, r, r * 1.25f, r * 1.25f, 0.2f, 0.0f, t, { 0.85f, 0.72f, 0.42f, 1.0f }, sk });
                    }
                    addLoftedTube(goldBucket, grip, 10, true, true);
                }

                // Swept Wing Crossguard (left & right along R)
                for (f32 side : { -1.0f, 1.0f })
                {
                    const Vec3 guardT = (R * side + T * 0.22f).normalized();
                    const Vec3 guardR = Vec3::cross(guardT, F).normalized();
                    std::vector<LoftRing> wing;
                    for (int i = 0; i <= 5; ++i)
                    {
                        const f32 t = static_cast<f32>(i) / 5.0f;
                        const f32 reach = t * 0.145f;
                        const f32 w = 0.026f * (1.0f - t * 0.72f);
                        const f32 h = 0.016f * (1.0f - t * 0.65f);
                        wing.push_back(LoftRing{ gripOrigin + T * 0.06f + guardT * reach, guardT, guardR, F, w, h, h, 0.4f, 0.0f, t, { 1.0f, 0.90f, 0.60f, 1.0f }, sk });
                    }
                    addLoftedTube(goldBucket, wing, 8, true, true);
                }

                // Double-Edged Beveled Steel Blade
                {
                    std::vector<LoftRing> blade;
                    const std::array<f32, 7> ds = { 0.065f, 0.16f, 0.35f, 0.58f, 0.78f, 0.92f, 1.02f };
                    const std::array<f32, 7> ws = { 0.044f, 0.048f, 0.045f, 0.040f, 0.032f, 0.016f, 0.002f };
                    const std::array<f32, 7> hs = { 0.014f, 0.014f, 0.013f, 0.011f, 0.009f, 0.005f, 0.001f };
                    for (usize i = 0; i < ds.size(); ++i)
                    {
                        blade.push_back(LoftRing{ gripOrigin + T * ds[i], T, R, F, ws[i], hs[i], hs[i], 0.0f, 0.0f, static_cast<f32>(i) / 6.0f, { 0.95f, 0.97f, 1.0f, 1.0f }, sk });
                    }
                    addLoftedTube(bladeBucket, blade, 4, true, true); // 4-sided diamond cross-section = razor-sharp beveled blade!
                }

                // Glowing Energy Fuller Core running down center of the blade
                {
                    std::vector<LoftRing> core;
                    for (int i = 0; i <= 5; ++i)
                    {
                        const f32 t = static_cast<f32>(i) / 5.0f;
                        const f32 dist = 0.09f + t * 0.76f;
                        const f32 w = 0.013f * (1.0f - t * 0.55f);
                        const f32 h = 0.016f * (1.0f - t * 0.35f);
                        core.push_back(LoftRing{ gripOrigin + T * dist, T, R, F, w, h, h, 0.0f, 0.0f, t, { 0.2f, 0.92f, 1.0f, 1.0f }, sk });
                    }
                    addLoftedTube(glowBucket, core, 6, true, true);
                }
            }

            std::unique_ptr<Mesh> finalize(const std::string& meshName)
            {
                auto mesh = std::make_unique<Mesh>(meshName);
                std::vector<Vertex> allVerts;
                std::vector<u32> allIndices;
                std::vector<SubMesh> subs;

                for (u32 slot = 0; slot < static_cast<u32>(m_buckets.size()); ++slot)
                {
                    auto& b = m_buckets[slot];
                    if (b.indices.empty()) continue;

                    // Compute smooth normals per submesh bucket before merging so armor plates & organic limbs stay crisp!
                    Mesh temp(b.name);
                    temp.setGeometry(b.vertices, b.indices);
                    temp.calculateNormals();
                    temp.calculateTangents();

                    const u32 vOffset = static_cast<u32>(allVerts.size());
                    const u32 iStart  = static_cast<u32>(allIndices.size());

                    allVerts.insert(allVerts.end(), temp.vertices().begin(), temp.vertices().end());
                    for (u32 idx : temp.indices()) allIndices.push_back(vOffset + idx);

                    subs.push_back(SubMesh{
                        .name = b.name,
                        .indexStart = iStart,
                        .indexCount = static_cast<u32>(temp.indices().size()),
                        .materialSlot = slot,
                        .defaultMaterialName = b.materialName,
                        .bounds = temp.bounds()
                    });
                }

                mesh->setGeometry(std::move(allVerts), std::move(allIndices));
                mesh->clearSubMeshes();
                for (auto& sm : subs) mesh->addSubMesh(std::move(sm));
                mesh->calculateBounds();
                return mesh;
            }

        private:
            std::vector<SubMeshBucket> m_buckets;
        };

        void addRotKey(AnimationClip& clip, u32 boneIdx, f32 t, const Vec3& eulerDeg)
        {
            for (auto& tr : clip.tracks)
            {
                if (tr.boneIndex == boneIdx)
                {
                    tr.rotations.push_back({ t, Quat::fromEulerDeg(eulerDeg) });
                    return;
                }
            }
            BoneTrack tr{};
            tr.boneIndex = boneIdx;
            tr.rotations.push_back({ t, Quat::fromEulerDeg(eulerDeg) });
            clip.tracks.push_back(std::move(tr));
        }

        void addPosKey(AnimationClip& clip, u32 boneIdx, f32 t, const Vec3& pos)
        {
            for (auto& tr : clip.tracks)
            {
                if (tr.boneIndex == boneIdx)
                {
                    tr.positions.push_back({ t, pos });
                    return;
                }
            }
            BoneTrack tr{};
            tr.boneIndex = boneIdx;
            tr.positions.push_back({ t, pos });
            clip.tracks.push_back(std::move(tr));
        }

        // Helper to build an anatomical swept limb (smoothly blended weights along 3 bones: upper -> lower -> end)
        void buildSculptedLimb(
            SculptCharacterBuilder& builder,
            u32 suitBucket, u32 armorBucket, u32 goldBucket,
            const std::vector<Vec3>& pts,
            const std::vector<f32>& radiiX,
            const std::vector<f32>& radiiZ,
            const std::vector<SkinInfluence>& skins,
            bool isLeg,
            f32 sideSign)
        {
            // 1. Continuous anatomical undersuit sleeve/leg
            std::vector<LoftRing> suitRings;
            suitRings.reserve(pts.size());
            for (usize i = 0; i < pts.size(); ++i)
            {
                Vec3 T;
                if (i == 0) T = (pts[1] - pts[0]).normalized();
                else if (i + 1 == pts.size()) T = (pts[i] - pts[i - 1]).normalized();
                else T = (pts[i + 1] - pts[i - 1]).normalized();

                Vec3 F = Vec3::unitZ();
                if (std::abs(Vec3::dot(T, F)) > 0.92f) F = Vec3::unitY();
                Vec3 R = Vec3::cross(T, F).normalized();
                F = Vec3::cross(R, T).normalized();

                suitRings.push_back(LoftRing{
                    pts[i], T, R, F,
                    radiiX[i], radiiZ[i], radiiZ[i] * 0.95f,
                    0.15f, 0.0f, static_cast<f32>(i) / static_cast<f32>(pts.size() - 1),
                    { 0.92f, 0.94f, 0.98f, 1.0f },
                    skins[i]
                });
            }
            builder.addLoftedTube(suitBucket, suitRings, 16, true, true);

            // 2. Sculpted outer armor segments (cuisses/greaves or bicep/vambrace) with crisp silhouettes
            if (isLeg)
            {
                // Sculpted Thigh Cuisse (rings 1..3)
                std::vector<LoftRing> thigh;
                for (usize i = 1; i <= 3; ++i)
                {
                    auto r = suitRings[i];
                    r.rx *= 1.18f; r.rzFront *= 1.24f; r.rzBack *= 1.14f;
                    r.squircle = 0.45f; r.ridgeAmp = 0.016f;
                    thigh.push_back(r);
                }
                builder.addLoftedTube(armorBucket, thigh, 16, true, true);

                // Sculpted Knee Guard (curved armored shell over joint pts[4])
                builder.addSculptedShell(
                    armorBucket,
                    pts[4] + Vec3{ sideSign * 0.005f, 0.01f, 0.045f },
                    { 0.064f, 0.088f, 0.052f },
                    Quat::fromEulerDeg({ 10.0f, 0.0f, 0.0f }),
                    0.15f * kPi, 0.85f * kPi, 0.15f * kPi, 0.85f * kPi,
                    12, 8, 0.012f, { 1.0f, 1.0f, 1.0f, 1.0f }, skins[4], 0.018f);

                // Gold Knee Crest trim
                builder.addSculptedShell(
                    goldBucket,
                    pts[4] + Vec3{ sideSign * 0.005f, 0.055f, 0.072f },
                    { 0.032f, 0.032f, 0.022f },
                    Quat::identity(),
                    0.1f * kPi, 0.9f * kPi, 0.2f * kPi, 0.8f * kPi,
                    8, 6, 0.0f, { 1.0f, 0.92f, 0.65f, 1.0f }, skins[4]);

                // Sculpted Flared Shin Greave (rings 5..7)
                std::vector<LoftRing> greave;
                for (usize i = 5; i <= 7; ++i)
                {
                    auto r = suitRings[i];
                    r.rx *= 1.24f; r.rzFront *= 1.32f; r.rzBack *= 1.16f;
                    r.squircle = 0.55f; r.ridgeAmp = 0.022f;
                    greave.push_back(r);
                }
                builder.addLoftedTube(armorBucket, greave, 16, true, true);

                // Sculpted Armored Sabaton Boot (continuous curved toe-box + heel!)
                const Vec3 ankle = pts[7];
                const SkinInfluence footSkin = skins.back();
                const Vec3 bootT = Vec3::unitZ();
                const Vec3 bootR = Vec3::unitX();
                const Vec3 bootF = Vec3::cross(bootR, bootT); // (0, -1, 0) -> Wait: cross((1,0,0),(0,0,1)) = (0,-1,0), check cross(T, F) = cross((0,0,1),(0,-1,0)) = (1,0,0) = R! EXACT!
                std::vector<LoftRing> boot;
                boot.push_back(LoftRing{ { ankle.x, 0.058f, ankle.z - 0.075f }, bootT, bootR, bootF, 0.052f, 0.052f, 0.052f, 0.5f, 0.0f, 0.0f, { 1,1,1,1 }, footSkin });
                boot.push_back(LoftRing{ { ankle.x, 0.068f, ankle.z + 0.005f }, bootT, bootR, bootF, 0.066f, 0.066f, 0.064f, 0.45f, 0.0f, 0.35f, { 1,1,1,1 }, footSkin });
                boot.push_back(LoftRing{ { ankle.x, 0.054f, ankle.z + 0.095f }, bootT, bootR, bootF, 0.064f, 0.052f, 0.054f, 0.5f, 0.0f, 0.72f, { 1,1,1,1 }, footSkin });
                boot.push_back(LoftRing{ { ankle.x, 0.036f, ankle.z + 0.165f }, bootT, bootR, bootF, 0.044f, 0.034f, 0.034f, 0.4f, 0.0f, 1.0f, { 1,1,1,1 }, footSkin });
                builder.addLoftedTube(armorBucket, boot, 14, true, true);
            }
            else
            {
                // Sculpted Forearm Vambrace Gauntlet (rings 4..6)
                std::vector<LoftRing> vambrace;
                for (usize i = 4; i <= 6; ++i)
                {
                    auto r = suitRings[i];
                    r.rx *= 1.24f; r.rzFront *= 1.24f; r.rzBack *= 1.20f;
                    r.squircle = 0.5f; r.ridgeAmp = 0.012f;
                    vambrace.push_back(r);
                }
                builder.addLoftedTube(armorBucket, vambrace, 14, true, true);

                // Gold Gauntlet Cuff Ring
                std::vector<LoftRing> cuff = { suitRings[4], suitRings[5] };
                cuff[0].rx *= 1.32f; cuff[0].rzFront *= 1.32f; cuff[0].rzBack *= 1.32f;
                cuff[1].center = Vec3::lerp(suitRings[4].center, suitRings[5].center, 0.35f);
                cuff[1].rx *= 1.30f; cuff[1].rzFront *= 1.30f; cuff[1].rzBack *= 1.30f;
                builder.addLoftedTube(goldBucket, cuff, 14, true, true);

                // Sculpted Gauntlet Hand + Articulated Fist Shell
                builder.addSculptedShell(
                    armorBucket,
                    pts.back() + Vec3{ 0.0f, -0.02f, 0.015f },
                    { 0.046f, 0.062f, 0.048f },
                    Quat::identity(),
                    0.0f, kTwoPi, 0.05f * kPi, 0.95f * kPi,
                    12, 8, 0.0f, { 0.96f, 0.97f, 1.0f, 1.0f }, skins.back());
            }
        }
    }

    // =========================================================================
    // 1. VALKYRIE SENTINEL — Sculpted 23-Bone Multi-Material Armored Hero
    // =========================================================================
    CharacterRigBundle HumanoidRigFactory::createSentinelCharacter()
    {
        CharacterRigBundle bundle;
        auto skel = std::make_unique<Skeleton>();
        skel->name = "Sentinel_Skeleton";

        // 23-Bone Hierarchical Humanoid + Dynamic 3-Bone Flowing Cape Rig
        enum B : i32
        {
            Root = 0, Hips, Spine, Chest, Neck, Head,
            ShoulderL, UpperArmL, ForearmL, HandL,
            ShoulderR, UpperArmR, ForearmR, HandR,
            CapeUpper, CapeMid, CapeLower,
            ThighL, ShinL, FootL,
            ThighR, ShinR, FootR
        };

        skel->bones = {
            { "Root",      -1,        {  0.00f,  0.00f,  0.00f }, Quat::identity(), Vec3::one() }, // 0
            { "Hips",      Root,      {  0.00f,  0.96f,  0.00f }, Quat::identity(), Vec3::one() }, // 1
            { "Spine",     Hips,      {  0.00f,  0.14f,  0.00f }, Quat::identity(), Vec3::one() }, // 2
            { "Chest",     Spine,     {  0.00f,  0.22f,  0.00f }, Quat::identity(), Vec3::one() }, // 3
            { "Neck",      Chest,     {  0.00f,  0.23f,  0.00f }, Quat::identity(), Vec3::one() }, // 4
            { "Head",      Neck,      {  0.00f,  0.10f,  0.01f }, Quat::identity(), Vec3::one() }, // 5

            { "ShoulderL", Chest,     { -0.17f,  0.18f,  0.00f }, Quat::identity(), Vec3::one() }, // 6
            { "UpperArmL", ShoulderL, { -0.09f, -0.02f,  0.00f }, Quat::identity(), Vec3::one() }, // 7
            { "ForearmL",  UpperArmL, { -0.04f, -0.29f,  0.02f }, Quat::identity(), Vec3::one() }, // 8
            { "HandL",     ForearmL,  { -0.02f, -0.26f,  0.03f }, Quat::identity(), Vec3::one() }, // 9

            { "ShoulderR", Chest,     {  0.17f,  0.18f,  0.00f }, Quat::identity(), Vec3::one() }, // 10
            { "UpperArmR", ShoulderR, {  0.09f, -0.02f,  0.00f }, Quat::identity(), Vec3::one() }, // 11
            { "ForearmR",  UpperArmR, {  0.04f, -0.29f,  0.02f }, Quat::identity(), Vec3::one() }, // 12
            { "HandR",     ForearmR,  {  0.02f, -0.26f,  0.03f }, Quat::identity(), Vec3::one() }, // 13

            { "CapeUpper", Chest,     {  0.00f,  0.18f, -0.14f }, Quat::identity(), Vec3::one() }, // 14
            { "CapeMid",   CapeUpper, {  0.00f, -0.36f, -0.07f }, Quat::identity(), Vec3::one() }, // 15
            { "CapeLower", CapeMid,   {  0.00f, -0.38f, -0.06f }, Quat::identity(), Vec3::one() }, // 16

            { "ThighL",    Hips,      { -0.115f,-0.04f,  0.00f }, Quat::identity(), Vec3::one() }, // 17
            { "ShinL",     ThighL,    {  0.00f, -0.44f,  0.00f }, Quat::identity(), Vec3::one() }, // 18
            { "FootL",     ShinL,     {  0.00f, -0.42f,  0.02f }, Quat::identity(), Vec3::one() }, // 19

            { "ThighR",    Hips,      {  0.115f,-0.04f,  0.00f }, Quat::identity(), Vec3::one() }, // 20
            { "ShinR",     ThighR,    {  0.00f, -0.44f,  0.00f }, Quat::identity(), Vec3::one() }, // 21
            { "FootR",     ShinR,     {  0.00f, -0.42f,  0.02f }, Quat::identity(), Vec3::one() }  // 22
        };
        skel->computeBindPoseMatrices();

        SculptCharacterBuilder builder;
        const u32 bArmor = builder.addBucket("ArmorPlates",  "SentinelArmor");
        const u32 bSuit  = builder.addBucket("Undersuit",    "CarbonFiber");
        const u32 bGold  = builder.addBucket("GildedTrim",   "BrushedGold");
        const u32 bGlow  = builder.addBucket("EnergyCore",   "AetherCyanGlow");
        const u32 bCape  = builder.addBucket("HeroCape",     "RoyalCrimsonCloth");

        // --- 1. CONTINUOUS ANATOMICAL TORSO + NECK (Watertight Swept Profile!) ---
        {
            const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
            std::vector<LoftRing> torso = {
                { { 0, 0.87f, 0.00f }, T, R, F, 0.145f, 0.105f, 0.115f, 0.20f, 0.000f, 0.00f, { 1,1,1,1 }, { Hips, Hips, 1.0f, 0.0f } },
                { { 0, 0.96f, 0.00f }, T, R, F, 0.172f, 0.118f, 0.128f, 0.25f, 0.000f, 0.14f, { 1,1,1,1 }, { Hips, Spine, 0.85f, 0.15f } },
                { { 0, 1.07f, 0.00f }, T, R, F, 0.148f, 0.108f, 0.108f, 0.20f, 0.000f, 0.30f, { 1,1,1,1 }, { Spine, Hips, 0.78f, 0.22f } },
                { { 0, 1.18f, 0.01f }, T, R, F, 0.168f, 0.122f, 0.115f, 0.22f, 0.000f, 0.48f, { 1,1,1,1 }, { Spine, Chest, 0.55f, 0.45f } },
                { { 0, 1.32f, 0.015f}, T, R, F, 0.212f, 0.145f, 0.132f, 0.25f, 0.000f, 0.68f, { 1,1,1,1 }, { Chest, Spine, 0.90f, 0.10f } },
                { { 0, 1.44f, 0.01f }, T, R, F, 0.225f, 0.132f, 0.126f, 0.22f, 0.000f, 0.82f, { 1,1,1,1 }, { Chest, Chest, 1.0f, 0.0f } },
                { { 0, 1.52f, 0.005f}, T, R, F, 0.135f, 0.095f, 0.095f, 0.10f, 0.000f, 0.90f, { 1,1,1,1 }, { Chest, Neck, 0.50f, 0.50f } },
                { { 0, 1.62f, 0.01f }, T, R, F, 0.068f, 0.068f, 0.072f, 0.05f, 0.000f, 1.00f, { 1,1,1,1 }, { Neck, Head, 0.60f, 0.40f } }
            };
            builder.addLoftedTube(bSuit, torso, 22, true, true);
        }

        // --- 2. SCULPTED ANATOMICAL BREASTPLATE + ABDOMINAL CUIRASS + BELT ---
        {
            const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
            std::vector<LoftRing> cuirass = {
                { { 0, 1.15f, 0.01f }, T, R, F, 0.172f, 0.132f, 0.122f, 0.50f, 0.016f, 0.00f, { 1,1,1,1 }, { Spine, Chest, 0.65f, 0.35f } },
                { { 0, 1.26f, 0.02f }, T, R, F, 0.205f, 0.158f, 0.138f, 0.55f, 0.028f, 0.35f, { 1,1,1,1 }, { Chest, Spine, 0.82f, 0.18f } },
                { { 0, 1.38f, 0.02f }, T, R, F, 0.238f, 0.172f, 0.148f, 0.58f, 0.032f, 0.72f, { 1,1,1,1 }, { Chest, Chest, 1.0f, 0.0f } },
                { { 0, 1.49f, 0.01f }, T, R, F, 0.205f, 0.138f, 0.134f, 0.45f, 0.014f, 1.00f, { 1,1,1,1 }, { Chest, Chest, 1.0f, 0.0f } }
            };
            builder.addLoftedTube(bArmor, cuirass, 22, true, true);

            // Armored Collar Gorget (Gold Trim)
            std::vector<LoftRing> gorget = {
                { { 0, 1.48f, 0.01f }, T, R, F, 0.152f, 0.122f, 0.118f, 0.35f, 0.015f, 0.0f, { 1,0.92f,0.68f,1 }, { Chest, Chest, 1, 0 } },
                { { 0, 1.545f,0.005f}, T, R, F, 0.122f, 0.105f, 0.108f, 0.30f, 0.010f, 1.0f, { 1,0.92f,0.68f,1 }, { Chest, Neck, 0.8f, 0.2f } }
            };
            builder.addLoftedTube(bGold, gorget, 18, true, true);

            // Sculpted Armored Utility Belt & Hip Tassets
            std::vector<LoftRing> belt = {
                { { 0, 0.96f, 0.005f}, T, R, F, 0.194f, 0.142f, 0.142f, 0.55f, 0.022f, 0.0f, { 1,0.92f,0.68f,1 }, { Hips, Hips, 1, 0 } },
                { { 0, 1.04f, 0.005f}, T, R, F, 0.184f, 0.134f, 0.134f, 0.50f, 0.018f, 1.0f, { 1,0.92f,0.68f,1 }, { Hips, Spine, 0.8f, 0.2f } }
            };
            builder.addLoftedTube(bGold, belt, 18, true, true);

            // Glowing Arc-Reactor Core recessed on sternum
            builder.addSculptedShell(
                bGlow,
                { 0.0f, 1.36f, 0.190f },
                { 0.056f, 0.056f, 0.026f },
                Quat::identity(),
                0.0f, kTwoPi, 0.0f, 0.55f * kPi,
                14, 6, 0.0f, { 0.2f, 0.95f, 1.0f, 1.0f }, { Chest, Chest, 1, 0 });

            // Side Armored Hip Tasset Plates
            for (f32 side : { -1.0f, 1.0f })
            {
                const u32 thighB = (side < 0.0f) ? ThighL : ThighR;
                builder.addSculptedShell(
                    bArmor,
                    { side * 0.165f, 0.90f, 0.02f },
                    { 0.065f, 0.145f, 0.105f },
                    Quat::fromEulerDeg({ 0.0f, side * -12.0f, side * 14.0f }),
                    (side > 0.0f ? -0.45f : 0.55f) * kPi, (side > 0.0f ? 0.45f : 1.45f) * kPi,
                    0.15f * kPi, 0.88f * kPi,
                    10, 8, 0.012f, { 1,1,1,1 }, { Hips, thighB, 0.65f, 0.35f }, 0.01f);
            }
        }

        // --- 3. SCULPTED AERO-KNIGHT HELMET + CURVED GLOWING VISOR + CREST ---
        {
            const Vec3 headC{ 0.0f, 1.725f, 0.018f };
            const SkinInfluence headSk{ Head, Head, 1.0f, 0.0f };
            // Main streamlined sculpted cranium & jaw shell
            builder.addSculptedShell(
                bArmor, headC, { 0.118f, 0.145f, 0.142f },
                Quat::fromEulerDeg({ -6.0f, 0.0f, 0.0f }),
                0.0f, kTwoPi, 0.02f * kPi, 0.94f * kPi,
                22, 14, 0.0f, { 1,1,1,1 }, headSk, 0.015f);

            // Recessed curved holographic cyan visor wrapping the front face
            builder.addSculptedShell(
                bGlow,
                headC + Vec3{ 0.0f, 0.008f, 0.028f },
                { 0.106f, 0.044f, 0.125f },
                Quat::identity(),
                0.18f * kPi, 0.82f * kPi, 0.25f * kPi, 0.78f * kPi,
                16, 6, 0.0f, { 0.15f, 0.95f, 1.0f, 1.0f }, headSk);

            // Swept Gold Aero Crown Crest running front-to-back over helmet
            const Vec3 crestT = Vec3{ 0.0f, 0.25f, -0.97f }.normalized();
            const Vec3 crestR = Vec3::unitX();
            const Vec3 crestF = Vec3::cross(crestR, crestT).normalized();
            std::vector<LoftRing> crest;
            for (int i = 0; i <= 7; ++i)
            {
                const f32 t = static_cast<f32>(i) / 7.0f;
                const f32 arch = std::sin(t * kPi);
                const Vec3 p = headC + Vec3{ 0.0f, 0.11f + arch * 0.055f, 0.11f - t * 0.24f };
                crest.push_back(LoftRing{ p, crestT, crestR, crestF, 0.014f + arch * 0.008f, 0.022f + arch * 0.026f, 0.018f, 0.3f, 0.0f, t, { 1,0.92f,0.65f,1 }, headSk });
            }
            builder.addLoftedTube(bGold, crest, 8, true, true);
        }

        // --- 4. LAYERED SCULPTED SHOULDER PAULDRONS (Left & Right) ---
        for (f32 side : { -1.0f, 1.0f })
        {
            const u32 shB  = (side < 0.0f) ? ShoulderL : ShoulderR;
            const u32 armB = (side < 0.0f) ? UpperArmL : UpperArmR;
            const SkinInfluence shSk{ shB, armB, 0.65f, 0.35f };
            // Upper sweeping pauldron dome
            builder.addSculptedShell(
                bArmor,
                { side * 0.255f, 1.475f, 0.005f },
                { 0.135f, 0.118f, 0.125f },
                Quat::fromEulerDeg({ 0.0f, 0.0f, side * -22.0f }),
                0.0f, kTwoPi, 0.05f * kPi, 0.62f * kPi,
                16, 10, 0.016f, { 1,1,1,1 }, shSk, 0.018f);

            // Gilded outer pauldron ridge
            builder.addSculptedShell(
                bGold,
                { side * 0.275f, 1.505f, 0.005f },
                { 0.125f, 0.045f, 0.132f },
                Quat::fromEulerDeg({ 0.0f, 0.0f, side * -22.0f }),
                0.0f, kTwoPi, 0.32f * kPi, 0.56f * kPi,
                14, 6, 0.0f, { 1,0.92f,0.65f,1 }, shSk);
        }

        // --- 5. SEAMLESS SCULPTED ARMS (Left & Right) ---
        for (f32 side : { -1.0f, 1.0f })
        {
            const u32 shB  = (side < 0.0f) ? ShoulderL : ShoulderR;
            const u32 upB  = (side < 0.0f) ? UpperArmL : UpperArmR;
            const u32 loB  = (side < 0.0f) ? ForearmL  : ForearmR;
            const u32 hdB  = (side < 0.0f) ? HandL     : HandR;

            std::vector<Vec3> pts = {
                { side * 0.20f, 1.46f, 0.00f },
                { side * 0.27f, 1.38f, 0.00f },
                { side * 0.29f, 1.26f, 0.008f },
                { side * 0.30f, 1.15f, 0.020f }, // elbow
                { side * 0.31f, 1.04f, 0.032f },
                { side * 0.315f,0.94f, 0.042f },
                { side * 0.32f, 0.86f, 0.050f }  // wrist
            };
            std::vector<f32> rx = { 0.072f, 0.068f, 0.056f, 0.048f, 0.054f, 0.044f, 0.036f };
            std::vector<f32> rz = { 0.070f, 0.066f, 0.058f, 0.050f, 0.052f, 0.044f, 0.034f };
            std::vector<SkinInfluence> sk = {
                { Chest, shB, 0.5f, 0.5f },
                { shB, upB, 0.35f, 0.65f },
                { upB, upB, 1.0f, 0.0f },
                { upB, loB, 0.50f, 0.50f },
                { loB, loB, 1.0f, 0.0f },
                { loB, hdB, 0.80f, 0.20f },
                { hdB, loB, 0.85f, 0.15f }
            };
            buildSculptedLimb(builder, bSuit, bArmor, bGold, pts, rx, rz, sk, false, side);
        }

        // --- 6. SEAMLESS SCULPTED LEGS + KNEE COPS + GREAVES + SABATONS ---
        for (f32 side : { -1.0f, 1.0f })
        {
            const u32 thB = (side < 0.0f) ? ThighL : ThighR;
            const u32 shB = (side < 0.0f) ? ShinL  : ShinR;
            const u32 ftB = (side < 0.0f) ? FootL  : FootR;

            std::vector<Vec3> pts = {
                { side * 0.112f, 0.94f, 0.00f },
                { side * 0.118f, 0.82f, 0.005f },
                { side * 0.120f, 0.69f, 0.008f },
                { side * 0.118f, 0.57f, 0.006f },
                { side * 0.116f, 0.48f, 0.004f }, // knee
                { side * 0.116f, 0.36f, -0.004f },
                { side * 0.116f, 0.22f, -0.002f },
                { side * 0.116f, 0.09f,  0.005f }  // ankle
            };
            std::vector<f32> rx = { 0.095f, 0.092f, 0.078f, 0.066f, 0.058f, 0.066f, 0.052f, 0.044f };
            std::vector<f32> rz = { 0.098f, 0.096f, 0.082f, 0.068f, 0.060f, 0.070f, 0.055f, 0.046f };
            std::vector<SkinInfluence> sk = {
                { Hips, thB, 0.55f, 0.45f },
                { thB, thB, 1.0f, 0.0f },
                { thB, thB, 1.0f, 0.0f },
                { thB, shB, 0.78f, 0.22f },
                { thB, shB, 0.50f, 0.50f },
                { shB, shB, 1.0f, 0.0f },
                { shB, ftB, 0.85f, 0.15f },
                { ftB, shB, 0.75f, 0.25f }
            };
            buildSculptedLimb(builder, bSuit, bArmor, bGold, pts, rx, rz, sk, true, side);
        }

        // --- 7. FLOWING MULTI-BONE HERO CAPE ---
        builder.addSculptedCape(
            bCape,
            { 0.0f, 1.49f, -0.115f },
            0.38f, 0.62f, 1.12f,
            12, 10,
            CapeUpper, CapeMid, CapeLower,
            { 0.92f, 0.14f, 0.18f, 1.0f });

        // --- 8. SCULPTED ENERGY GREATSWORD IN RIGHT HAND ---
        builder.addSculptedBlade(bArmor, bGold, bGlow, { 0.32f, 0.84f, 0.08f }, HandR);

        bundle.mesh = builder.finalize("Sentinel_Character");

        // --- 9. 7 FLUID SKELETAL ANIMATION CLIPS ---
        // Clip 1: Idle (heroic breathing + subtle combat stance + flowing cape sway)
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Idle"; clip->duration = 2.6f; clip->looping = true;
            addPosKey(*clip, Hips, 0.0f, { 0, 0.96f, 0 }); addPosKey(*clip, Hips, 1.3f, { 0, 0.98f, 0 }); addPosKey(*clip, Hips, 2.6f, { 0, 0.96f, 0 });
            addRotKey(*clip, Chest, 0.0f, { 1.5f, -4.0f, 0 }); addRotKey(*clip, Chest, 1.3f, { -1.5f, 4.0f, 0 }); addRotKey(*clip, Chest, 2.6f, { 1.5f, -4.0f, 0 });
            addRotKey(*clip, Head, 0.0f, { 0, 4.0f, 0 }); addRotKey(*clip, Head, 1.3f, { -2.0f, -4.0f, 0 }); addRotKey(*clip, Head, 2.6f, { 0, 4.0f, 0 });
            addRotKey(*clip, UpperArmL, 0.0f, { 8, 0, -9 }); addRotKey(*clip, UpperArmL, 1.3f, { 12, 0, -12 }); addRotKey(*clip, UpperArmL, 2.6f, { 8, 0, -9 });
            addRotKey(*clip, ForearmL, 0.0f, { -18, 0, 0 }); addRotKey(*clip, ForearmL, 1.3f, { -24, 0, 0 }); addRotKey(*clip, ForearmL, 2.6f, { -18, 0, 0 });
            addRotKey(*clip, UpperArmR, 0.0f, { 14, -8, 12 }); addRotKey(*clip, UpperArmR, 1.3f, { 18, -6, 15 }); addRotKey(*clip, UpperArmR, 2.6f, { 14, -8, 12 });
            addRotKey(*clip, ForearmR, 0.0f, { -26, 0, 0 }); addRotKey(*clip, ForearmR, 1.3f, { -32, 0, 0 }); addRotKey(*clip, ForearmR, 2.6f, { -26, 0, 0 });
            addRotKey(*clip, CapeUpper, 0.0f, { 8, 0, 0 }); addRotKey(*clip, CapeUpper, 1.3f, { 14, 0, 3 }); addRotKey(*clip, CapeUpper, 2.6f, { 8, 0, 0 });
            addRotKey(*clip, CapeMid,   0.0f, { 5, 0, 0 }); addRotKey(*clip, CapeMid,   1.3f, { 12, 0, -4 }); addRotKey(*clip, CapeMid,   2.6f, { 5, 0, 0 });
            addRotKey(*clip, CapeLower, 0.0f, { 4, 0, 0 }); addRotKey(*clip, CapeLower, 1.3f, { 10, 0, 5 }); addRotKey(*clip, CapeLower, 2.6f, { 4, 0, 0 });
            bundle.clips.push_back(std::move(clip));
        }

        // Clip 2: Walk
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Walk"; clip->duration = 0.92f; clip->looping = true;
            const f32 d = clip->duration;
            addPosKey(*clip, Hips, 0.00f*d, { 0, 0.95f, 0 }); addPosKey(*clip, Hips, 0.25f*d, { 0, 0.99f, 0 });
            addPosKey(*clip, Hips, 0.50f*d, { 0, 0.95f, 0 }); addPosKey(*clip, Hips, 0.75f*d, { 0, 0.99f, 0 });
            addPosKey(*clip, Hips, 1.00f*d, { 0, 0.95f, 0 });
            addRotKey(*clip, Chest, 0.0f, { 5, 7, 0 }); addRotKey(*clip, Chest, 0.5f*d, { 5, -7, 0 }); addRotKey(*clip, Chest, d, { 5, 7, 0 });

            addRotKey(*clip, ThighL, 0.0f, { -28, 0, 0 }); addRotKey(*clip, ThighL, 0.5f*d, { 26, 0, 0 }); addRotKey(*clip, ThighL, d, { -28, 0, 0 });
            addRotKey(*clip, ShinL,  0.0f, { 10, 0, 0 });  addRotKey(*clip, ShinL, 0.25f*d, { 46, 0, 0 }); addRotKey(*clip, ShinL, 0.5f*d, { 10, 0, 0 }); addRotKey(*clip, ShinL, d, { 10, 0, 0 });
            addRotKey(*clip, ThighR, 0.0f, { 26, 0, 0 });  addRotKey(*clip, ThighR, 0.5f*d, { -28, 0, 0 }); addRotKey(*clip, ThighR, d, { 26, 0, 0 });
            addRotKey(*clip, ShinR,  0.0f, { 10, 0, 0 });  addRotKey(*clip, ShinR, 0.75f*d, { 46, 0, 0 }); addRotKey(*clip, ShinR, d, { 10, 0, 0 });

            addRotKey(*clip, UpperArmL, 0.0f, { 24, 0, -8 }); addRotKey(*clip, UpperArmL, 0.5f*d, { -24, 0, -8 }); addRotKey(*clip, UpperArmL, d, { 24, 0, -8 });
            addRotKey(*clip, ForearmL,  0.0f, { -22, 0, 0 }); addRotKey(*clip, ForearmL,  0.5f*d, { -32, 0, 0 }); addRotKey(*clip, ForearmL,  d, { -22, 0, 0 });
            addRotKey(*clip, UpperArmR, 0.0f, { -12, 0, 12 }); addRotKey(*clip, UpperArmR, 0.5f*d, { 18, 0, 14 }); addRotKey(*clip, UpperArmR, d, { -12, 0, 12 });
            addRotKey(*clip, ForearmR,  0.0f, { -26, 0, 0 }); addRotKey(*clip, ForearmR,  0.5f*d, { -18, 0, 0 }); addRotKey(*clip, ForearmR,  d, { -26, 0, 0 });

            addRotKey(*clip, CapeUpper, 0.0f, { 22, 0, 0 }); addRotKey(*clip, CapeUpper, 0.5f*d, { 28, 0, 0 }); addRotKey(*clip, CapeUpper, d, { 22, 0, 0 });
            addRotKey(*clip, CapeMid,   0.0f, { 16, 0, -5 }); addRotKey(*clip, CapeMid,  0.5f*d, { 22, 0, 5 }); addRotKey(*clip, CapeMid,   d, { 16, 0, -5 });
            bundle.clips.push_back(std::move(clip));
        }

        // Clip 3: Run (athletic forward lean, billowing cape, dynamic sword carry)
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Run"; clip->duration = 0.54f; clip->looping = true;
            const f32 d = clip->duration;
            addPosKey(*clip, Hips, 0.00f*d, { 0, 0.90f, 0 }); addPosKey(*clip, Hips, 0.25f*d, { 0, 1.00f, 0 });
            addPosKey(*clip, Hips, 0.50f*d, { 0, 0.90f, 0 }); addPosKey(*clip, Hips, 0.75f*d, { 0, 1.00f, 0 });
            addPosKey(*clip, Hips, 1.00f*d, { 0, 0.90f, 0 });
            addRotKey(*clip, Spine, 0.0f, { 14, 0, 0 });
            addRotKey(*clip, Chest, 0.0f, { 10, 13, 0 }); addRotKey(*clip, Chest, 0.5f*d, { 10, -13, 0 }); addRotKey(*clip, Chest, d, { 10, 13, 0 });
            addRotKey(*clip, Head,  0.0f, { -16, 0, 0 });

            addRotKey(*clip, ThighL, 0.0f, { -52, 0, 0 }); addRotKey(*clip, ThighL, 0.5f*d, { 44, 0, 0 }); addRotKey(*clip, ThighL, d, { -52, 0, 0 });
            addRotKey(*clip, ShinL,  0.0f, { 18, 0, 0 });  addRotKey(*clip, ShinL, 0.25f*d, { 84, 0, 0 }); addRotKey(*clip, ShinL, 0.5f*d, { 24, 0, 0 }); addRotKey(*clip, ShinL, d, { 18, 0, 0 });
            addRotKey(*clip, ThighR, 0.0f, { 44, 0, 0 });  addRotKey(*clip, ThighR, 0.5f*d, { -52, 0, 0 }); addRotKey(*clip, ThighR, d, { 44, 0, 0 });
            addRotKey(*clip, ShinR,  0.0f, { 24, 0, 0 });  addRotKey(*clip, ShinR, 0.75f*d, { 84, 0, 0 }); addRotKey(*clip, ShinR, d, { 24, 0, 0 });

            addRotKey(*clip, UpperArmL, 0.0f, { 50, 0, -10 }); addRotKey(*clip, UpperArmL, 0.5f*d, { -48, 0, -10 }); addRotKey(*clip, UpperArmL, d, { 50, 0, -10 });
            addRotKey(*clip, ForearmL,  0.0f, { -72, 0, 0 });  addRotKey(*clip, ForearmL,  0.5f*d, { -64, 0, 0 });  addRotKey(*clip, ForearmL,  d, { -72, 0, 0 });
            addRotKey(*clip, UpperArmR, 0.0f, { 24, -18, 22 }); addRotKey(*clip, UpperArmR, 0.5f*d, { 34, -14, 24 }); addRotKey(*clip, UpperArmR, d, { 24, -18, 22 });
            addRotKey(*clip, ForearmR,  0.0f, { -32, 0, 0 });

            addRotKey(*clip, CapeUpper, 0.0f, { 48, 0, 0 }); addRotKey(*clip, CapeUpper, 0.5f*d, { 58, 0, 0 }); addRotKey(*clip, CapeUpper, d, { 48, 0, 0 });
            addRotKey(*clip, CapeMid,   0.0f, { 24, 0, -8 }); addRotKey(*clip, CapeMid,  0.5f*d, { 32, 0, 8 }); addRotKey(*clip, CapeMid,   d, { 24, 0, -8 });
            addRotKey(*clip, CapeLower, 0.0f, { 18, 0, 10 }); addRotKey(*clip, CapeLower,0.5f*d, { 28, 0, -10 }); addRotKey(*clip, CapeLower, d, { 18, 0, 10 });
            bundle.clips.push_back(std::move(clip));
        }

        // Clip 4: Jump
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Jump"; clip->duration = 0.65f; clip->looping = true;
            addPosKey(*clip, Hips, 0.0f, { 0, 1.00f, 0 }); addPosKey(*clip, Hips, 0.32f, { 0, 1.04f, 0 }); addPosKey(*clip, Hips, 0.65f, { 0, 1.00f, 0 });
            addRotKey(*clip, Spine, 0.0f, { 10, 0, 0 });
            addRotKey(*clip, ThighL, 0.0f, { -46, 0, -6 }); addRotKey(*clip, ShinL, 0.0f, { 72, 0, 0 });
            addRotKey(*clip, ThighR, 0.0f, { -20, 0,  6 }); addRotKey(*clip, ShinR, 0.0f, { 42, 0, 0 });
            addRotKey(*clip, UpperArmL, 0.0f, { -54, 0, -28 }); addRotKey(*clip, ForearmL, 0.0f, { -35, 0, 0 });
            addRotKey(*clip, UpperArmR, 0.0f, { -38, 0,  32 }); addRotKey(*clip, ForearmR, 0.0f, { -24, 0, 0 });
            addRotKey(*clip, CapeUpper, 0.0f, { 62, 0, 0 }); addRotKey(*clip, CapeMid, 0.0f, { 28, 0, 0 });
            bundle.clips.push_back(std::move(clip));
        }

        // Clip 5: Attack (Heroic diagonal Greatsword Slash!)
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Attack"; clip->duration = 0.56f; clip->looping = false;
            addRotKey(*clip, Spine, 0.00f, { 8, -32, 0 });
            addRotKey(*clip, Spine, 0.16f, { 12, -48, 0 });
            addRotKey(*clip, Spine, 0.34f, { 18, 46, 0 });
            addRotKey(*clip, Spine, 0.56f, { 2, 0, 0 });

            addRotKey(*clip, UpperArmR, 0.00f, { -95, -35, 45 });
            addRotKey(*clip, UpperArmR, 0.16f, { -128, -42, 55 });
            addRotKey(*clip, UpperArmR, 0.34f, { 32, 65, -24 });
            addRotKey(*clip, UpperArmR, 0.56f, { 14, -8, 12 });

            addRotKey(*clip, ForearmR, 0.00f, { -42, 0, 0 });
            addRotKey(*clip, ForearmR, 0.16f, { -22, 0, 0 });
            addRotKey(*clip, ForearmR, 0.34f, { -14, 0, 0 });
            addRotKey(*clip, ForearmR, 0.56f, { -26, 0, 0 });

            addRotKey(*clip, UpperArmL, 0.00f, { 24, 0, -25 });
            addRotKey(*clip, UpperArmL, 0.34f, { 42, 0, -38 });
            addRotKey(*clip, UpperArmL, 0.56f, { 8, 0, -9 });

            addRotKey(*clip, CapeUpper, 0.00f, { 25, 22, 0 });
            addRotKey(*clip, CapeUpper, 0.34f, { 55, -35, 0 });
            addRotKey(*clip, CapeUpper, 0.56f, { 12, 0, 0 });
            bundle.clips.push_back(std::move(clip));
        }

        // Clip 6: Dash (Streamlined Aero-Lunge)
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Dash"; clip->duration = 0.35f; clip->looping = true;
            addPosKey(*clip, Hips, 0.0f, { 0, 0.88f, 0.12f });
            addRotKey(*clip, Spine, 0.0f, { 34, 0, 0 });
            addRotKey(*clip, Head,  0.0f, { -28, 0, 0 });
            addRotKey(*clip, UpperArmL, 0.0f, { 58, 0, -18 });
            addRotKey(*clip, UpperArmR, 0.0f, { 54, 0,  22 });
            addRotKey(*clip, ThighL, 0.0f, { -32, 0, 0 }); addRotKey(*clip, ShinL, 0.0f, { 55, 0, 0 });
            addRotKey(*clip, ThighR, 0.0f, {  42, 0, 0 }); addRotKey(*clip, ShinR, 0.0f, { 22, 0, 0 });
            addRotKey(*clip, CapeUpper, 0.0f, { 78, 0, 0 }); addRotKey(*clip, CapeMid, 0.0f, { 18, 0, 0 });
            bundle.clips.push_back(std::move(clip));
        }

        // Clip 7: EmoteWave
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "EmoteWave"; clip->duration = 1.6f; clip->looping = true;
            addRotKey(*clip, Chest, 0.0f, { -4, -6, 0 }); addRotKey(*clip, Chest, 0.8f, { -4, 6, 0 }); addRotKey(*clip, Chest, 1.6f, { -4, -6, 0 });
            addRotKey(*clip, UpperArmL, 0.0f, { -142, 0, -28 }); addRotKey(*clip, UpperArmL, 1.6f, { -142, 0, -28 });
            addRotKey(*clip, ForearmL, 0.0f, { -20, 0, -24 }); addRotKey(*clip, ForearmL, 0.4f, { -20, 0, 26 });
            addRotKey(*clip, ForearmL, 0.8f, { -20, 0, -24 }); addRotKey(*clip, ForearmL, 1.2f, { -20, 0, 26 });
            addRotKey(*clip, ForearmL, 1.6f, { -20, 0, -24 });
            addRotKey(*clip, Head, 0.0f, { -4, 8, 5 }); addRotKey(*clip, Head, 0.8f, { -4, -8, -5 }); addRotKey(*clip, Head, 1.6f, { -4, 8, 5 });
            bundle.clips.push_back(std::move(clip));
        }

        bundle.skeleton = std::move(skel);
        return bundle;
    }

    // =========================================================================
    // 2. AETHER GOLEM — Sculpted 17-Bone Ancient Stone & Gold Guardian NPC
    // =========================================================================
    CharacterRigBundle HumanoidRigFactory::createAetherGolem()
    {
        CharacterRigBundle bundle;
        auto skel = std::make_unique<Skeleton>();
        skel->name = "Golem_Skeleton";

        enum G : i32
        {
            Root = 0, Hips, Torso, Head,
            ArmUpperL, ArmLowerL, FistL,
            ArmUpperR, ArmLowerR, FistR,
            LegUpperL, LegLowerL, FootL,
            LegUpperR, LegLowerR, FootR,
            CoreCrystal
        };

        skel->bones = {
            { "Root",        -1,        {  0.00f,  0.00f, 0.00f }, Quat::identity(), Vec3::one() },
            { "Hips",        Root,      {  0.00f,  1.05f, 0.00f }, Quat::identity(), Vec3::one() },
            { "Torso",       Hips,      {  0.00f,  0.32f, 0.00f }, Quat::identity(), Vec3::one() },
            { "Head",        Torso,     {  0.00f,  0.54f, 0.04f }, Quat::identity(), Vec3::one() },

            { "ArmUpperL",   Torso,     { -0.46f,  0.34f, 0.00f }, Quat::identity(), Vec3::one() },
            { "ArmLowerL",   ArmUpperL, { -0.08f, -0.42f, 0.02f }, Quat::identity(), Vec3::one() },
            { "FistL",       ArmLowerL, { -0.02f, -0.38f, 0.03f }, Quat::identity(), Vec3::one() },

            { "ArmUpperR",   Torso,     {  0.46f,  0.34f, 0.00f }, Quat::identity(), Vec3::one() },
            { "ArmLowerR",   ArmUpperR, {  0.08f, -0.42f, 0.02f }, Quat::identity(), Vec3::one() },
            { "FistR",       ArmLowerR, {  0.02f, -0.38f, 0.03f }, Quat::identity(), Vec3::one() },

            { "LegUpperL",   Hips,      { -0.22f, -0.06f, 0.00f }, Quat::identity(), Vec3::one() },
            { "LegLowerL",   LegUpperL, {  0.00f, -0.48f, 0.00f }, Quat::identity(), Vec3::one() },
            { "FootL",       LegLowerL, {  0.00f, -0.45f, 0.04f }, Quat::identity(), Vec3::one() },

            { "LegUpperR",   Hips,      {  0.22f, -0.06f, 0.00f }, Quat::identity(), Vec3::one() },
            { "LegLowerR",   LegUpperR, {  0.00f, -0.48f, 0.00f }, Quat::identity(), Vec3::one() },
            { "FootR",       LegLowerR, {  0.00f, -0.45f, 0.04f }, Quat::identity(), Vec3::one() },

            { "CoreCrystal", Torso,     {  0.00f,  0.20f, 0.24f }, Quat::identity(), Vec3::one() }
        };
        skel->computeBindPoseMatrices();

        SculptCharacterBuilder builder;
        const u32 bStone = builder.addBucket("CarvedBasalt", "ObsidianBasalt");
        const u32 bGold  = builder.addBucket("RunicGold",    "BrushedGold");
        const u32 bCore  = builder.addBucket("MoltenCore",   "MoltenEmber");

        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();

        // Massive V-tapered Sculpted Stone Torso
        {
            std::vector<LoftRing> body = {
                { { 0, 0.96f, 0.00f }, T, R, F, 0.28f, 0.20f, 0.20f, 0.65f, 0.00f, 0.00f, { 1,1,1,1 }, { Hips, Hips, 1, 0 } },
                { { 0, 1.18f, 0.00f }, T, R, F, 0.24f, 0.18f, 0.18f, 0.60f, 0.00f, 0.25f, { 1,1,1,1 }, { Hips, Torso, 0.55f, 0.45f } },
                { { 0, 1.46f, 0.02f }, T, R, F, 0.42f, 0.28f, 0.25f, 0.72f, 0.04f, 0.60f, { 1,1,1,1 }, { Torso, Torso, 1, 0 } },
                { { 0, 1.78f, 0.01f }, T, R, F, 0.48f, 0.27f, 0.26f, 0.75f, 0.03f, 0.88f, { 1,1,1,1 }, { Torso, Torso, 1, 0 } },
                { { 0, 1.92f, 0.00f }, T, R, F, 0.30f, 0.20f, 0.20f, 0.55f, 0.00f, 1.00f, { 1,1,1,1 }, { Torso, Head, 0.85f, 0.15f } }
            };
            builder.addLoftedTube(bStone, body, 12, true, true);

            // Ornate Gold Shoulder Yoke & Rune Belt
            std::vector<LoftRing> yoke = {
                { { 0, 1.76f, 0.01f }, T, R, F, 0.50f, 0.29f, 0.28f, 0.70f, 0.02f, 0.0f, { 1,0.9f,0.6f,1 }, { Torso, Torso, 1, 0 } },
                { { 0, 1.86f, 0.01f }, T, R, F, 0.46f, 0.26f, 0.26f, 0.65f, 0.02f, 1.0f, { 1,0.9f,0.6f,1 }, { Torso, Torso, 1, 0 } }
            };
            builder.addLoftedTube(bGold, yoke, 12, true, true);
        }

        // Glowing Faceted Amber Chest Core
        {
            std::vector<LoftRing> core = {
                { { 0, 1.44f, 0.26f }, T, R, F, 0.02f, 0.02f, 0.02f, 0.0f, 0.0f, 0.0f, { 1,0.7f,0.2f,1 }, { CoreCrystal, CoreCrystal, 1, 0 } },
                { { 0, 1.57f, 0.30f }, T, R, F, 0.11f, 0.09f, 0.07f, 0.0f, 0.0f, 0.5f, { 1,0.8f,0.3f,1 }, { CoreCrystal, CoreCrystal, 1, 0 } },
                { { 0, 1.70f, 0.26f }, T, R, F, 0.02f, 0.02f, 0.02f, 0.0f, 0.0f, 1.0f, { 1,0.7f,0.2f,1 }, { CoreCrystal, CoreCrystal, 1, 0 } }
            };
            builder.addLoftedTube(bCore, core, 6, true, true);
        }

        // Sculpted Monolith Horned Head + Glowing Eye Slit
        {
            const SkinInfluence hSk{ Head, Head, 1, 0 };
            std::vector<LoftRing> head = {
                { { 0, 1.88f, 0.04f }, T, R, F, 0.14f, 0.15f, 0.14f, 0.65f, 0.02f, 0.0f, { 1,1,1,1 }, hSk },
                { { 0, 2.04f, 0.05f }, T, R, F, 0.17f, 0.17f, 0.16f, 0.72f, 0.03f, 0.5f, { 1,1,1,1 }, hSk },
                { { 0, 2.18f, 0.03f }, T, R, F, 0.11f, 0.12f, 0.13f, 0.60f, 0.01f, 1.0f, { 1,1,1,1 }, hSk }
            };
            builder.addLoftedTube(bStone, head, 10, true, true);
            builder.addSculptedShell(bCore, { 0, 2.04f, 0.18f }, { 0.10f, 0.028f, 0.06f }, Quat::identity(), 0.15f*kPi, 0.85f*kPi, 0.2f*kPi, 0.8f*kPi, 10, 4, 0.0f, { 1,0.75f,0.2f,1 }, hSk);

            // Swept Gold Crown Horns
            for (f32 side : { -1.0f, 1.0f })
            {
                const Vec3 hT = Vec3{ side * 0.6f, 0.75f, -0.25f }.normalized();
                const Vec3 hR = Vec3::cross(hT, F).normalized();
                const Vec3 hF = Vec3::cross(hR, hT).normalized();
                std::vector<LoftRing> horn;
                for (int i = 0; i <= 4; ++i)
                {
                    const f32 t = static_cast<f32>(i) / 4.0f;
                    const f32 r = 0.042f * (1.0f - t * 0.82f);
                    horn.push_back(LoftRing{ Vec3{ side * 0.13f, 2.09f, 0.04f } + hT * (t * 0.24f), hT, hR, hF, r, r, r, 0.3f, 0.0f, t, { 1,0.9f,0.6f,1 }, hSk });
                }
                builder.addLoftedTube(bGold, horn, 8, true, true);
            }
        }

        // Heavy Sculpted Stone Arms + Monolithic Gauntlets
        for (f32 side : { -1.0f, 1.0f })
        {
            const u32 uB = (side < 0.0f) ? ArmUpperL : ArmUpperR;
            const u32 lB = (side < 0.0f) ? ArmLowerL : ArmLowerR;
            const u32 fB = (side < 0.0f) ? FistL     : FistR;

            builder.addSculptedShell(bStone, { side * 0.48f, 1.72f, 0.0f }, { 0.20f, 0.20f, 0.20f }, Quat::fromEulerDeg({ 0, 0, side * -18.0f }), 0, kTwoPi, 0.05f*kPi, 0.75f*kPi, 12, 8, 0.0f, { 1,1,1,1 }, { Torso, uB, 0.5f, 0.5f });

            std::vector<LoftRing> arm = {
                { { side * 0.48f, 1.66f, 0.00f }, T, R, F, 0.13f, 0.13f, 0.13f, 0.6f, 0, 0.0f, { 1,1,1,1 }, { uB, uB, 1, 0 } },
                { { side * 0.54f, 1.32f, 0.02f }, T, R, F, 0.11f, 0.11f, 0.11f, 0.6f, 0, 0.4f, { 1,1,1,1 }, { uB, lB, 0.5f, 0.5f } },
                { { side * 0.57f, 1.02f, 0.05f }, T, R, F, 0.16f, 0.16f, 0.15f, 0.7f, 0.02f, 0.75f, { 1,1,1,1 }, { lB, lB, 1, 0 } },
                { { side * 0.58f, 0.76f, 0.06f }, T, R, F, 0.17f, 0.17f, 0.16f, 0.75f, 0.02f, 1.0f, { 1,1,1,1 }, { fB, lB, 0.8f, 0.2f } }
            };
            builder.addLoftedTube(bStone, arm, 10, true, true);
        }

        // Heavy Sculpted Stone Legs
        for (f32 side : { -1.0f, 1.0f })
        {
            const u32 uB = (side < 0.0f) ? LegUpperL : LegUpperR;
            const u32 lB = (side < 0.0f) ? LegLowerL : LegLowerR;
            const u32 fB = (side < 0.0f) ? FootL     : FootR;

            std::vector<LoftRing> leg = {
                { { side * 0.22f, 0.98f, 0.00f }, T, R, F, 0.15f, 0.15f, 0.15f, 0.65f, 0, 0.0f, { 1,1,1,1 }, { Hips, uB, 0.4f, 0.6f } },
                { { side * 0.23f, 0.58f, 0.01f }, T, R, F, 0.12f, 0.12f, 0.12f, 0.60f, 0, 0.45f, { 1,1,1,1 }, { uB, lB, 0.5f, 0.5f } },
                { { side * 0.23f, 0.26f, 0.02f }, T, R, F, 0.16f, 0.17f, 0.15f, 0.70f, 0.02f, 0.78f, { 1,1,1,1 }, { lB, fB, 0.7f, 0.3f } },
                { { side * 0.23f, 0.02f, 0.06f }, T, R, F, 0.17f, 0.20f, 0.14f, 0.75f, 0.02f, 1.0f, { 1,1,1,1 }, { fB, fB, 1, 0 } }
            };
            builder.addLoftedTube(bStone, leg, 10, true, true);
        }

        bundle.mesh = builder.finalize("Aether_Golem");

        // Golem Idle Clip
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Golem_Idle"; clip->duration = 3.2f; clip->looping = true;
            addPosKey(*clip, Hips, 0.0f, { 0, 1.05f, 0 }); addPosKey(*clip, Hips, 1.6f, { 0, 1.09f, 0 }); addPosKey(*clip, Hips, 3.2f, { 0, 1.05f, 0 });
            addRotKey(*clip, Torso, 0.0f, { 2, -6, 0 }); addRotKey(*clip, Torso, 1.6f, { -2, 6, 0 }); addRotKey(*clip, Torso, 3.2f, { 2, -6, 0 });
            addRotKey(*clip, CoreCrystal, 0.0f, { 0, 0, 0 }); addRotKey(*clip, CoreCrystal, 1.6f, { 0, 180, 0 }); addRotKey(*clip, CoreCrystal, 3.2f, { 0, 360, 0 });
            addRotKey(*clip, ArmUpperL, 0.0f, { 6, 0, -8 }); addRotKey(*clip, ArmUpperL, 1.6f, { 12, 0, -12 }); addRotKey(*clip, ArmUpperL, 3.2f, { 6, 0, -8 });
            addRotKey(*clip, ArmUpperR, 0.0f, { 6, 0,  8 }); addRotKey(*clip, ArmUpperR, 1.6f, { 12, 0,  12 }); addRotKey(*clip, ArmUpperR, 3.2f, { 6, 0,  8 });
            bundle.clips.push_back(std::move(clip));
        }

        // Golem Heavy March Walk Clip
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Golem_Walk"; clip->duration = 1.4f; clip->looping = true;
            const f32 d = clip->duration;
            addPosKey(*clip, Hips, 0.0f, { 0, 1.02f, 0 }); addPosKey(*clip, Hips, 0.25f*d, { 0, 1.09f, 0 });
            addPosKey(*clip, Hips, 0.5f*d, { 0, 1.02f, 0 }); addPosKey(*clip, Hips, 0.75f*d, { 0, 1.09f, 0 });
            addPosKey(*clip, Hips, d, { 0, 1.02f, 0 });
            addRotKey(*clip, Torso, 0.0f, { 6, 9, 4 }); addRotKey(*clip, Torso, 0.5f*d, { 6, -9, -4 }); addRotKey(*clip, Torso, d, { 6, 9, 4 });
            addRotKey(*clip, LegUpperL, 0.0f, { -24, 0, 0 }); addRotKey(*clip, LegUpperL, 0.5f*d, { 22, 0, 0 }); addRotKey(*clip, LegUpperL, d, { -24, 0, 0 });
            addRotKey(*clip, LegLowerL, 0.0f, { 8, 0, 0 }); addRotKey(*clip, LegLowerL, 0.25f*d, { 34, 0, 0 }); addRotKey(*clip, LegLowerL, d, { 8, 0, 0 });
            addRotKey(*clip, LegUpperR, 0.0f, { 22, 0, 0 }); addRotKey(*clip, LegUpperR, 0.5f*d, { -24, 0, 0 }); addRotKey(*clip, LegUpperR, d, { 22, 0, 0 });
            addRotKey(*clip, LegLowerR, 0.0f, { 8, 0, 0 }); addRotKey(*clip, LegLowerR, 0.75f*d, { 34, 0, 0 }); addRotKey(*clip, LegLowerR, d, { 8, 0, 0 });
            addRotKey(*clip, ArmUpperL, 0.0f, { 22, 0, -10 }); addRotKey(*clip, ArmUpperL, 0.5f*d, { -22, 0, -10 }); addRotKey(*clip, ArmUpperL, d, { 22, 0, -10 });
            addRotKey(*clip, ArmUpperR, 0.0f, { -22, 0, 10 }); addRotKey(*clip, ArmUpperR, 0.5f*d, { 22, 0, 10 }); addRotKey(*clip, ArmUpperR, d, { -22, 0, 10 });
            bundle.clips.push_back(std::move(clip));
        }

        // Golem Slam Clip
        {
            auto clip = std::make_unique<AnimationClip>();
            clip->name = "Golem_Slam"; clip->duration = 1.2f; clip->looping = true;
            addRotKey(*clip, Torso, 0.0f, { -12, 0, 0 }); addRotKey(*clip, Torso, 0.5f, { -22, 0, 0 }); addRotKey(*clip, Torso, 0.8f, { 28, 0, 0 }); addRotKey(*clip, Torso, 1.2f, { -12, 0, 0 });
            addRotKey(*clip, ArmUpperL, 0.0f, { -120, 0, -18 }); addRotKey(*clip, ArmUpperL, 0.5f, { -145, 0, -22 }); addRotKey(*clip, ArmUpperL, 0.8f, { 38, 0, -10 }); addRotKey(*clip, ArmUpperL, 1.2f, { -120, 0, -18 });
            addRotKey(*clip, ArmUpperR, 0.0f, { -120, 0,  18 }); addRotKey(*clip, ArmUpperR, 0.5f, { -145, 0,  22 }); addRotKey(*clip, ArmUpperR, 0.8f, { 38, 0,  10 }); addRotKey(*clip, ArmUpperR, 1.2f, { -120, 0,  18 });
            bundle.clips.push_back(std::move(clip));
        }

        bundle.skeleton = std::move(skel);
        return bundle;
    }

    f32 evaluateEase(EaseMode mode, f32 t) noexcept
    {
        t = std::clamp(t, 0.0f, 1.0f);
        switch (mode)
        {
            case EaseMode::Linear: return t;
            case EaseMode::SmoothStep: return t * t * (3.0f - 2.0f * t);
            case EaseMode::EaseInOutCubic:
                return (t < 0.5f) ? (4.0f * t * t * t) : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
            case EaseMode::Bounce:
            {
                const f32 n1 = 7.5625f, d1 = 2.75f;
                if (t < 1.0f / d1) return n1 * t * t;
                if (t < 2.0f / d1) { t -= 1.5f / d1; return n1 * t * t + 0.75f; }
                if (t < 2.5f / d1) { t -= 2.25f / d1; return n1 * t * t + 0.9375f; }
                t -= 2.625f / d1;
                return n1 * t * t + 0.984375f;
            }
        }
        return t;
    }

    void sampleMotionKeyframes(const std::vector<MotionKeyframe>& keys, f32 time, MotionKeyframe& outSample) noexcept
    {
        if (keys.empty()) return;
        if (keys.size() == 1 || time <= keys.front().time)
        {
            outSample = keys.front();
            return;
        }
        if (time >= keys.back().time)
        {
            outSample = keys.back();
            return;
        }

        for (usize i = 0; i + 1 < keys.size(); ++i)
        {
            if (time >= keys[i].time && time <= keys[i + 1].time)
            {
                const f32 span = (std::max)(1e-5f, keys[i + 1].time - keys[i].time);
                const f32 rawU = (time - keys[i].time) / span;
                const f32 u    = evaluateEase(keys[i].ease, rawU);

                outSample.time             = time;
                outSample.position         = Vec3::lerp(keys[i].position, keys[i + 1].position, u);
                outSample.rotationDeg      = Vec3::lerp(keys[i].rotationDeg, keys[i + 1].rotationDeg, u);
                outSample.scale            = Vec3::lerp(keys[i].scale, keys[i + 1].scale, u);
                const Vec4& c0 = keys[i].colorTint;
                const Vec4& c1 = keys[i + 1].colorTint;
                outSample.colorTint        = { c0.x + (c1.x - c0.x) * u, c0.y + (c1.y - c0.y) * u,
                                               c0.z + (c1.z - c0.z) * u, c0.w + (c1.w - c0.w) * u };
                outSample.lightIntensity   = (keys[i].lightIntensity >= 0.0f && keys[i + 1].lightIntensity >= 0.0f)
                                                ? (keys[i].lightIntensity + (keys[i + 1].lightIntensity - keys[i].lightIntensity) * u)
                                                : keys[i].lightIntensity;
                outSample.lightColor       = Vec3::lerp(keys[i].lightColor, keys[i + 1].lightColor, u);
                outSample.emissiveStrength = (keys[i].emissiveStrength >= 0.0f && keys[i + 1].emissiveStrength >= 0.0f)
                                                ? (keys[i].emissiveStrength + (keys[i + 1].emissiveStrength - keys[i].emissiveStrength) * u)
                                                : keys[i].emissiveStrength;
                outSample.cameraFov        = keys[i].cameraFov + (keys[i + 1].cameraFov - keys[i].cameraFov) * u;
                outSample.ease             = keys[i].ease;
                return;
            }
        }
        outSample = keys.back();
    }
}

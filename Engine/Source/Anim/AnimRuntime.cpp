#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/FighterClips.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace acheron::anim
{
    using namespace content;
    using namespace world;

    namespace
    {
        constexpr f32 kInvSqrt2 = 0.7071067811865475244f;

        // ---- Binary read/write helpers ----------------------------------------------
        struct BinWriter
        {
            std::vector<u8> buf;
            template <typename T>
            void writePod(const T& v)
            {
                const auto* p = reinterpret_cast<const u8*>(&v);
                buf.insert(buf.end(), p, p + sizeof(T));
            }
            void writeBytes(const void* data, usize n)
            {
                if (!n) return;
                const auto* p = static_cast<const u8*>(data);
                buf.insert(buf.end(), p, p + n);
            }
            void writeStr(const std::string& s)
            {
                const u32 len = static_cast<u32>(s.size());
                writePod(len);
                writeBytes(s.data(), len);
            }
        };

        struct BinReader
        {
            const u8* data{ nullptr };
            usize size{ 0 };
            usize pos{ 0 };

            [[nodiscard]] bool fits(usize count, usize elemSize) const noexcept
            {
                if (elemSize == 0) return true;
                return count <= (size - pos) / elemSize;
            }
            template <typename T>
            bool readPod(T& out)
            {
                if (pos + sizeof(T) > size) return false;
                std::memcpy(&out, data + pos, sizeof(T));
                pos += sizeof(T);
                return true;
            }
            bool readBytes(void* dst, usize n)
            {
                if (pos + n > size) return false;
                if (n) std::memcpy(dst, data + pos, n);
                pos += n;
                return true;
            }
            bool readStr(std::string& out)
            {
                u32 len = 0;
                if (!readPod(len) || pos + len > size) return false;
                out.assign(reinterpret_cast<const char*>(data + pos), len);
                pos += len;
                return true;
            }
        };

        // ---- Quaternion helpers -----------------------------------------------------
        Quat canonicalQuat(const Quat& q) noexcept
        {
            Quat n = q.normalized();
            if (n.w < 0.0f) { n.x = -n.x; n.y = -n.y; n.z = -n.z; n.w = -n.w; }
            return n;
        }

        f32 quatAngleRad(const Quat& a, const Quat& b) noexcept
        {
            const Quat diff = a * b.conjugate();
            const f32 sinHalf = std::sqrt(diff.x * diff.x + diff.y * diff.y + diff.z * diff.z);
            return 2.0f * std::atan2(sinHalf, std::abs(diff.w));
        }

        Vec3 quatToRotVec(const Quat& qIn) noexcept
        {
            const Quat q = canonicalQuat(qIn);
            const Vec3 v{ q.x, q.y, q.z };
            const f32 sinHalf = v.length();
            if (sinHalf < 1e-6f) return v * 2.0f;
            const f32 angle = 2.0f * std::atan2(sinHalf, q.w);
            return v * (angle / sinHalf);
        }

        Quat rotVecToQuat(const Vec3& rv) noexcept
        {
            const f32 angle = rv.length();
            if (angle < 1e-6f)
            {
                const Vec3 half = rv * 0.5f;
                return Quat{ half.x, half.y, half.z, 1.0f }.normalized();
            }
            const f32 half = angle * 0.5f;
            const f32 s = std::sin(half) / angle;
            return Quat{ rv.x * s, rv.y * s, rv.z * s, std::cos(half) }.normalized();
        }

        // Exact Y-twist quaternion from swing-twist decomposition around +Y.
        Quat extractYawQuat(const Quat& q) noexcept
        {
            const f32 lenSq = q.y * q.y + q.w * q.w;
            if (lenSq < 1e-10f) return Quat::identity();
            const f32 inv = 1.0f / std::sqrt(lenSq);
            Quat out{ 0.0f, q.y * inv, 0.0f, q.w * inv };
            if (out.w < 0.0f) { out.y = -out.y; out.w = -out.w; }
            return out;
        }

        // ---- Fast quantized position pack/unpack ------------------------------------
        u16 packTimeU16(f32 t, f32 dur) noexcept
        {
            const f32 u = dur > 1e-6f ? std::clamp(t / dur, 0.0f, 1.0f) : 0.0f;
            return static_cast<u16>(std::lround(u * 65535.0f));
        }

        f32 unpackTimeU16(u16 qt, f32 dur) noexcept
        {
            return (static_cast<f32>(qt) / 65535.0f) * dur;
        }

        CompressedPosKey packPosKey(f32 t, f32 dur, const Vec3& v, const Vec3& mn, const Vec3& ext) noexcept
        {
            auto qComp = [](f32 val, f32 lo, f32 span) -> u16 {
                if (span <= 1e-7f) return 0;
                const f32 u = std::clamp((val - lo) / span, 0.0f, 1.0f);
                return static_cast<u16>(std::lround(u * 65535.0f));
            };
            return { packTimeU16(t, dur), qComp(v.x, mn.x, ext.x), qComp(v.y, mn.y, ext.y), qComp(v.z, mn.z, ext.z) };
        }

        Vec3 unpackPosKey(const CompressedPosKey& k, const Vec3& mn, const Vec3& ext) noexcept
        {
            constexpr f32 inv = 1.0f / 65535.0f;
            return {
                mn.x + static_cast<f32>(k.x) * inv * ext.x,
                mn.y + static_cast<f32>(k.y) * inv * ext.y,
                mn.z + static_cast<f32>(k.z) * inv * ext.z
            };
        }

        // ---- Fast O(1)-hinted interval lookup ---------------------------------------
        template <typename KeyT, typename TimeFn>
        usize findIntervalHinted(const KeyT* keys, usize count, f32 t, u32* hint, TimeFn&& getTime) noexcept
        {
            if (count <= 2) return 0;
            usize h = hint ? static_cast<usize>(*hint) : 0;
            if (h + 1 < count)
            {
                const f32 t0 = getTime(keys[h]);
                const f32 t1 = getTime(keys[h + 1]);
                if (t >= t0 && t <= t1) return h;
                // Sequential forward step (most common case: 1 key advance)
                if (h + 2 < count && t >= t1 && t <= getTime(keys[h + 2]))
                {
                    ++h;
                    if (hint) *hint = static_cast<u32>(h);
                    return h;
                }
            }
            // Fallback: binary search
            usize lo = 0, hi = count - 1;
            while (lo + 1 < hi)
            {
                const usize mid = (lo + hi) >> 1;
                if (getTime(keys[mid]) <= t) lo = mid;
                else hi = mid;
            }
            if (hint) *hint = static_cast<u32>(lo);
            return lo;
        }

        Vec3 sampleVec3Hinted(const std::vector<KeyframeVec3>& keys, f32 t, const Vec3& fallback, u32* hint) noexcept
        {
            const usize n = keys.size();
            if (n == 0) return fallback;
            if (n == 1 || t <= keys[0].time) { if (hint) *hint = 0; return keys[0].value; }
            if (t >= keys[n - 1].time) { if (hint) *hint = static_cast<u32>(n - 2); return keys[n - 1].value; }
            const usize idx = findIntervalHinted(keys.data(), n, t, hint, [](const KeyframeVec3& k) { return k.time; });
            const KeyframeVec3& a = keys[idx];
            const KeyframeVec3& b = keys[idx + 1];
            const f32 span = b.time - a.time;
            const f32 alpha = span > 1e-6f ? std::clamp((t - a.time) / span, 0.0f, 1.0f) : 0.0f;
            return Vec3::lerp(a.value, b.value, alpha);
        }

        Quat sampleQuatHinted(const std::vector<KeyframeQuat>& keys, f32 t, const Quat& fallback, u32* hint) noexcept
        {
            const usize n = keys.size();
            if (n == 0) return fallback;
            if (n == 1 || t <= keys[0].time) { if (hint) *hint = 0; return keys[0].value; }
            if (t >= keys[n - 1].time) { if (hint) *hint = static_cast<u32>(n - 2); return keys[n - 1].value; }
            const usize idx = findIntervalHinted(keys.data(), n, t, hint, [](const KeyframeQuat& k) { return k.time; });
            const KeyframeQuat& a = keys[idx];
            const KeyframeQuat& b = keys[idx + 1];
            const f32 span = b.time - a.time;
            const f32 alpha = span > 1e-6f ? std::clamp((t - a.time) / span, 0.0f, 1.0f) : 0.0f;
            return Quat::slerp(a.value, b.value, alpha);
        }

        f32 sampleF32Hinted(const std::vector<KeyframeF32>& keys, f32 t, f32 fallback, u32* hint) noexcept
        {
            const usize n = keys.size();
            if (n == 0) return fallback;
            if (n == 1 || t <= keys[0].time) { if (hint) *hint = 0; return keys[0].value; }
            if (t >= keys[n - 1].time) { if (hint) *hint = static_cast<u32>(n - 2); return keys[n - 1].value; }
            const usize idx = findIntervalHinted(keys.data(), n, t, hint, [](const KeyframeF32& k) { return k.time; });
            const KeyframeF32& a = keys[idx];
            const KeyframeF32& b = keys[idx + 1];
            const f32 span = b.time - a.time;
            const f32 alpha = span > 1e-6f ? std::clamp((t - a.time) / span, 0.0f, 1.0f) : 0.0f;
            return a.value + (b.value - a.value) * alpha;
        }

        Vec3 sampleCompressedPosHinted(const CompressedPosKey* keys, u32 count, f32 dur,
                                       const Vec3& mn, const Vec3& ext, f32 t, const Vec3& fallback, u32* hint) noexcept
        {
            if (count == 0) return fallback;
            if (count == 1) { if (hint) *hint = 0; return unpackPosKey(keys[0], mn, ext); }
            const f32 tFirst = unpackTimeU16(keys[0].time, dur);
            if (t <= tFirst) { if (hint) *hint = 0; return unpackPosKey(keys[0], mn, ext); }
            const f32 tLast = unpackTimeU16(keys[count - 1].time, dur);
            if (t >= tLast) { if (hint) *hint = count - 2; return unpackPosKey(keys[count - 1], mn, ext); }
            const usize idx = findIntervalHinted(keys, count, t, hint, [dur](const CompressedPosKey& k) { return unpackTimeU16(k.time, dur); });
            const f32 tA = unpackTimeU16(keys[idx].time, dur);
            const f32 tB = unpackTimeU16(keys[idx + 1].time, dur);
            const f32 span = tB - tA;
            const f32 alpha = span > 1e-6f ? std::clamp((t - tA) / span, 0.0f, 1.0f) : 0.0f;
            return Vec3::lerp(unpackPosKey(keys[idx], mn, ext), unpackPosKey(keys[idx + 1], mn, ext), alpha);
        }

        Quat sampleCompressedQuatHinted(const CompressedQuatKey* keys, u32 count, f32 dur,
                                        f32 t, const Quat& fallback, u32* hint) noexcept
        {
            if (count == 0) return fallback;
            if (count == 1) { if (hint) *hint = 0; return unpackQuatSmallestThree(keys[0].a, keys[0].b, keys[0].c); }
            const f32 tFirst = unpackTimeU16(keys[0].time, dur);
            if (t <= tFirst) { if (hint) *hint = 0; return unpackQuatSmallestThree(keys[0].a, keys[0].b, keys[0].c); }
            const f32 tLast = unpackTimeU16(keys[count - 1].time, dur);
            if (t >= tLast) { if (hint) *hint = count - 2; return unpackQuatSmallestThree(keys[count - 1].a, keys[count - 1].b, keys[count - 1].c); }
            const usize idx = findIntervalHinted(keys, count, t, hint, [dur](const CompressedQuatKey& k) { return unpackTimeU16(k.time, dur); });
            const f32 tA = unpackTimeU16(keys[idx].time, dur);
            const f32 tB = unpackTimeU16(keys[idx + 1].time, dur);
            const f32 span = tB - tA;
            const f32 alpha = span > 1e-6f ? std::clamp((t - tA) / span, 0.0f, 1.0f) : 0.0f;
            return Quat::slerp(unpackQuatSmallestThree(keys[idx].a, keys[idx].b, keys[idx].c),
                               unpackQuatSmallestThree(keys[idx + 1].a, keys[idx + 1].b, keys[idx + 1].c), alpha);
        }

        // ---- Recursive Douglas-Peucker error-bounded key reduction ------------------
        void reducePosKeysRec(const std::vector<CompressedPosKey>& src, usize lo, usize hi,
                              f32 dur, const Vec3& mn, const Vec3& ext, f32 tol, std::vector<u8>& keep)
        {
            if (hi <= lo + 1) return;
            const f32 tLo = unpackTimeU16(src[lo].time, dur);
            const f32 tHi = unpackTimeU16(src[hi].time, dur);
            const f32 span = tHi - tLo;
            const Vec3 pLo = unpackPosKey(src[lo], mn, ext);
            const Vec3 pHi = unpackPosKey(src[hi], mn, ext);
            f32 worstErr = -1.0f;
            usize worstIdx = lo;
            for (usize i = lo + 1; i < hi; ++i)
            {
                const f32 ti = unpackTimeU16(src[i].time, dur);
                const f32 alpha = span > 1e-6f ? std::clamp((ti - tLo) / span, 0.0f, 1.0f) : 0.0f;
                const Vec3 interp = Vec3::lerp(pLo, pHi, alpha);
                const f32 err = (unpackPosKey(src[i], mn, ext) - interp).length();
                if (err > worstErr) { worstErr = err; worstIdx = i; }
            }
            if (worstErr > tol)
            {
                keep[worstIdx] = 1;
                reducePosKeysRec(src, lo, worstIdx, dur, mn, ext, tol, keep);
                reducePosKeysRec(src, worstIdx, hi, dur, mn, ext, tol, keep);
            }
        }

        void reduceQuatKeysRec(const std::vector<CompressedQuatKey>& src, usize lo, usize hi,
                               f32 dur, f32 reach, f32 tolMeters, std::vector<u8>& keep)
        {
            if (hi <= lo + 1) return;
            const f32 tLo = unpackTimeU16(src[lo].time, dur);
            const f32 tHi = unpackTimeU16(src[hi].time, dur);
            const f32 span = tHi - tLo;
            const Quat qLo = unpackQuatSmallestThree(src[lo].a, src[lo].b, src[lo].c);
            const Quat qHi = unpackQuatSmallestThree(src[hi].a, src[hi].b, src[hi].c);
            f32 worstErr = -1.0f;
            usize worstIdx = lo;
            for (usize i = lo + 1; i < hi; ++i)
            {
                const f32 ti = unpackTimeU16(src[i].time, dur);
                const f32 alpha = span > 1e-6f ? std::clamp((ti - tLo) / span, 0.0f, 1.0f) : 0.0f;
                const Quat interp = Quat::slerp(qLo, qHi, alpha);
                const Quat actual = unpackQuatSmallestThree(src[i].a, src[i].b, src[i].c);
                const f32 errMeters = reach * quatAngleRad(actual, interp);
                if (errMeters > worstErr) { worstErr = errMeters; worstIdx = i; }
            }
            if (worstErr > tolMeters)
            {
                keep[worstIdx] = 1;
                reduceQuatKeysRec(src, lo, worstIdx, dur, reach, tolMeters, keep);
                reduceQuatKeysRec(src, worstIdx, hi, dur, reach, tolMeters, keep);
            }
        }

        // ---- Global registries (thread-safe) ----------------------------------------
        std::atomic<bool> g_inertialBlendingEnabled{ true };

        std::mutex g_statsMutex;
        AnimSystemStats g_lastAnimStats{};

        std::mutex g_maskMutex;
        std::atomic<u32> g_maskVersion{ 1 };
        std::unordered_map<u64, std::vector<BoneMask>> g_skeletonMasks;
        std::unordered_map<std::string, BoneMask> g_boneMasks;
        bool g_builtinMasksInit = false;

        void ensureBuiltinMasksLocked()
        {
            if (g_builtinMasksInit) return;
            g_builtinMasksInit = true;
            auto reg = [](BoneMask m) { g_boneMasks[m.name] = std::move(m); };

            {
                BoneMask m; m.name = "FullBody"; m.defaultWeight = 1.0f;
                reg(std::move(m));
            }
            {
                BoneMask m; m.name = "UpperBody"; m.defaultWeight = 0.0f;
                m.branches = { { "Spine1", 1.0f }, { "Spine", 1.0f } };
                reg(std::move(m));
            }
            {
                BoneMask m; m.name = "RightArm"; m.defaultWeight = 0.0f;
                m.branches = { { "ClavicleR", 1.0f }, { "UpperArmR", 1.0f } };
                reg(std::move(m));
            }
            {
                BoneMask m; m.name = "LeftArm"; m.defaultWeight = 0.0f;
                m.branches = { { "ClavicleL", 1.0f }, { "UpperArmL", 1.0f } };
                reg(std::move(m));
            }
            {
                BoneMask m; m.name = "Head"; m.defaultWeight = 0.0f;
                m.branches = { { "Neck", 1.0f }, { "Head", 1.0f } };
                reg(std::move(m));
            }
            {
                BoneMask m; m.name = "LowerBody"; m.defaultWeight = 0.0f;
                m.boneWeights = { { "Hips", 1.0f } };
                m.branches = { { "ThighR", 1.0f }, { "ThighL", 1.0f } };
                reg(std::move(m));
            }
        }

        std::mutex g_hookMutex;
        std::vector<RegisteredPoseHook> g_poseHooks;
        u32 g_nextHookId = 1;

        template <typename F>
        void eachCharacterMesh(Scene& scene, ecs::EntityId character, F&& fn)
        {
            if (!scene.isValid(character)) return;
            const auto visit = [&](auto&& self, ecs::EntityId e) -> void {
                if (auto* s = scene.registry().tryGet<SkinnedMeshComponent>(e)) fn(e, *s);
                for (const ecs::EntityId c : scene.childrenOf(e))
                    if (!scene.registry().has<CharacterControllerComponent>(c)) self(self, c);
            };
            visit(visit, character);
        }

        i32 resolveRootBoneIndex(const SkeletonAsset& skel, const AnimClipAsset& clip) noexcept
        {
            if (!clip.rootBone.empty())
            {
                const i32 bi = skel.findBone(clip.rootBone);
                if (bi >= 0) return bi;
            }
            if (!skel.bones.empty()) return 0;
            return -1;
        }

        void sampleRootAt(const SkeletonAsset& skel, const AnimClipAsset& clip, f32 t,
                          AnimSampleCursor* cursor, Vec3& outPos, Quat& outYaw)
        {
            const i32 rootIdx = cursor ? cursor->rootBoneIndex : resolveRootBoneIndex(skel, clip);
            if (rootIdx < 0 || static_cast<usize>(rootIdx) >= skel.bones.size())
            {
                outPos = {};
                outYaw = Quat::identity();
                return;
            }
            const f32 dur = (std::max)(clip.duration, 1e-4f);
            const f32 tc = std::clamp(t, 0.0f, dur);
            outPos = skel.bones[static_cast<usize>(rootIdx)].restPosition;
            Quat rot = skel.bones[static_cast<usize>(rootIdx)].restRotation;

            if (clip.compressed.valid)
            {
                const auto& cd = clip.compressed;
                for (usize ti = 0; ti < cd.tracks.size(); ++ti)
                {
                    const i32 bi = (cursor && ti < cursor->boneMap.size()) ? cursor->boneMap[ti] :
                                   (cd.tracks[ti].boneIndex >= 0 && static_cast<usize>(cd.tracks[ti].boneIndex) < skel.bones.size()
                                        ? cd.tracks[ti].boneIndex
                                        : skel.findBone(cd.tracks[ti].boneName));
                    if (bi != rootIdx) continue;
                    const CompressedTrack& tr = cd.tracks[ti];
                    if (tr.posCount > 0)
                        outPos = sampleCompressedPosHinted(cd.positions.data() + tr.posOffset, tr.posCount, dur, tr.posMin, tr.posExtent, tc, outPos, nullptr);
                    if (tr.rotCount > 0)
                        rot = sampleCompressedQuatHinted(cd.rotations.data() + tr.rotOffset, tr.rotCount, dur, tc, rot, nullptr);
                    break;
                }
            }
            else
            {
                for (usize ti = 0; ti < clip.tracks.size(); ++ti)
                {
                    const i32 bi = (cursor && ti < cursor->boneMap.size()) ? cursor->boneMap[ti] :
                                   (clip.tracks[ti].boneIndex >= 0 && static_cast<usize>(clip.tracks[ti].boneIndex) < skel.bones.size()
                                        ? clip.tracks[ti].boneIndex
                                        : skel.findBone(clip.tracks[ti].boneName));
                    if (bi != rootIdx) continue;
                    const BoneTrack& tr = clip.tracks[ti];
                    if (!tr.positions.empty()) outPos = sampleVec3Hinted(tr.positions, tc, outPos, nullptr);
                    if (!tr.rotations.empty()) rot    = sampleQuatHinted(tr.rotations, tc, rot, nullptr);
                    break;
                }
            }
            outYaw = extractYawQuat(rot);
        }

        void composeRootMotion(RootMotionDelta& dst, const RootMotionDelta& add) noexcept
        {
            if (!add.valid) return;
            if (!dst.valid) { dst = add; return; }
            dst.translation += dst.rotation.rotate(add.translation);
            dst.rotation = canonicalQuat(dst.rotation * add.rotation);
        }

        void mergeCurves(std::vector<std::pair<u32, f32>>& base,
                         const std::vector<std::pair<u32, f32>>& over,
                         f32 weight, bool additive,
                         const std::vector<std::pair<u32, f32>>* ref = nullptr)
        {
            if (additive)
            {
                for (const auto& [h, val] : over)
                {
                    f32 rVal = 0.0f;
                    if (ref)
                    {
                        for (const auto& [rh, rv] : *ref) if (rh == h) { rVal = rv; break; }
                    }
                    const f32 delta = (val - rVal) * weight;
                    if (std::abs(delta) < 1e-7f) continue;
                    bool found = false;
                    for (auto& [bh, bv] : base) if (bh == h) { bv += delta; found = true; break; }
                    if (!found) base.emplace_back(h, delta);
                }
            }
            else
            {
                for (auto& [bh, bv] : base) bv *= (1.0f - weight);
                for (const auto& [h, val] : over)
                {
                    bool found = false;
                    for (auto& [bh, bv] : base) if (bh == h) { bv += val * weight; found = true; break; }
                    if (!found) base.emplace_back(h, val * weight);
                }
            }
        }
    }

    // =================================================================================
    // Smallest-three 48-bit quaternion quantization
    // =================================================================================
    void packQuatSmallestThree(const Quat& qIn, u16& a, u16& b, u16& c) noexcept
    {
        const Quat q = qIn.normalized();
        f32 comp[4] = { q.x, q.y, q.z, q.w };
        u32 largest = 0;
        f32 maxAbs = std::abs(comp[0]);
        for (u32 i = 1; i < 4; ++i)
        {
            const f32 av = std::abs(comp[i]);
            if (av > maxAbs) { maxAbs = av; largest = i; }
        }
        if (comp[largest] < 0.0f)
            for (f32& v : comp) v = -v;

        u16 packed[3]{};
        u32 out = 0;
        for (u32 i = 0; i < 4; ++i)
        {
            if (i == largest) continue;
            const f32 u = std::clamp((comp[i] / kInvSqrt2) * 0.5f + 0.5f, 0.0f, 1.0f);
            packed[out++] = static_cast<u16>(std::lround(u * 32767.0f)) & 0x7FFFu;
        }
        a = static_cast<u16>(packed[0] | ((largest & 1u) << 15));
        b = static_cast<u16>(packed[1] | (((largest >> 1) & 1u) << 15));
        c = packed[2];
    }

    Quat unpackQuatSmallestThree(u16 a, u16 b, u16 c) noexcept
    {
        const u32 largest = ((a >> 15) & 1u) | (((b >> 15) & 1u) << 1);
        constexpr f32 inv = 1.0f / 32767.0f;
        const f32 v[3] = {
            (static_cast<f32>(a & 0x7FFFu) * inv * 2.0f - 1.0f) * kInvSqrt2,
            (static_cast<f32>(b & 0x7FFFu) * inv * 2.0f - 1.0f) * kInvSqrt2,
            (static_cast<f32>(c & 0x7FFFu) * inv * 2.0f - 1.0f) * kInvSqrt2
        };
        const f32 rem = std::sqrt((std::max)(0.0f, 1.0f - (v[0] * v[0] + v[1] * v[1] + v[2] * v[2])));
        f32 comp[4]{};
        u32 idx = 0;
        for (u32 i = 0; i < 4; ++i) comp[i] = (i == largest) ? rem : v[idx++];
        return Quat{ comp[0], comp[1], comp[2], comp[3] }.normalized();
    }

    // =================================================================================
    // Error-bounded clip compression
    // =================================================================================
    usize estimateUncompressedClipBytes(const AnimClipAsset& clip) noexcept
    {
        usize bytes = 64 + clip.name.size() + clip.rootBone.size();
        for (const BoneTrack& t : clip.tracks)
        {
            bytes += 20 + t.boneName.size();
            bytes += t.positions.size() * sizeof(KeyframeVec3);
            bytes += t.rotations.size() * sizeof(KeyframeQuat);
            bytes += t.scales.size() * sizeof(KeyframeVec3);
        }
        for (const MorphTrack& m : clip.morphs) bytes += 12 + m.name.size() + m.keys.size() * sizeof(KeyframeF32);
        for (const FloatCurve& c : clip.curves) bytes += 12 + c.name.size() + c.keys.size() * sizeof(KeyframeF32);
        for (const AnimEvent& e : clip.events)  bytes += 12 + e.name.size();
        return bytes;
    }

    ClipCompressionReport compressAnimClip(AnimClipAsset& clip, const SkeletonAsset* skel, f32 toleranceMeters)
    {
        ClipCompressionReport rep{};
        const f32 dur = (std::max)(clip.duration, 1e-4f);
        const f32 tol = (std::max)(toleranceMeters, 1e-5f);
        rep.uncompressedBytes = estimateUncompressedClipBytes(clip);

        // Compute per-bone subtree reach & chain depth when skeleton is provided.
        std::vector<f32> boneReach;
        std::vector<f32> boneDepthBudget;
        if (skel && !skel->bones.empty())
        {
            const usize n = skel->bones.size();
            Pose rest;
            rest.setRestPose(*skel);
            std::vector<Mat4> bindModel;
            computeModelMatrices(*skel, rest, bindModel);
            boneReach.assign(n, 0.15f);
            std::vector<u32> depth(n, 1);
            std::vector<u32> subHeight(n, 0);
            for (usize i = 0; i < n; ++i)
            {
                const i32 p = skel->bones[i].parentIndex;
                if (p >= 0 && static_cast<usize>(p) < i) depth[i] = depth[static_cast<usize>(p)] + 1;
            }
            for (usize i = 0; i < n; ++i)
            {
                const Vec3 pi = bindModel[i].getTranslation();
                for (i32 a = skel->bones[i].parentIndex; a >= 0 && static_cast<usize>(a) < n; a = skel->bones[static_cast<usize>(a)].parentIndex)
                {
                    const usize au = static_cast<usize>(a);
                    const f32 dist = (pi - bindModel[au].getTranslation()).length() + 0.15f;
                    boneReach[au] = (std::max)(boneReach[au], dist);
                    subHeight[au] = (std::max)(subHeight[au], depth[i] - depth[au]);
                }
            }
            boneDepthBudget.resize(n, 1.0f);
            for (usize i = 0; i < n; ++i)
                boneDepthBudget[i] = static_cast<f32>((std::max)(1u, depth[i] + subHeight[i]));
        }

        u32 totalKeysBefore = 0;
        for (const BoneTrack& tr : clip.tracks)
            totalKeysBefore += static_cast<u32>(tr.positions.size() + tr.rotations.size() + tr.scales.size());
        rep.keysBefore = totalKeysBefore;

        auto buildCompressed = [&](f32 scaleFactor) -> CompressedClipData {
            CompressedClipData cd{};
            cd.valid = true;
            cd.uncompressedBytes = static_cast<u32>(rep.uncompressedBytes);
            cd.tracks.reserve(clip.tracks.size());

            for (const BoneTrack& tr : clip.tracks)
            {
                i32 bi = tr.boneIndex;
                if (skel && (bi < 0 || static_cast<usize>(bi) >= skel->bones.size()) && !tr.boneName.empty())
                    bi = skel->findBone(tr.boneName);

                const f32 reach = (skel && bi >= 0 && static_cast<usize>(bi) < boneReach.size()) ? boneReach[static_cast<usize>(bi)] : 1.0f;
                const f32 chainDiv = (skel && bi >= 0 && static_cast<usize>(bi) < boneDepthBudget.size()) ? boneDepthBudget[static_cast<usize>(bi)] : 2.0f;
                const f32 trackTol = (tol * scaleFactor) / chainDiv;

                CompressedTrack ct{};
                ct.boneIndex = tr.boneIndex;
                ct.boneName  = tr.boneName;

                // Positions
                if (!tr.positions.empty())
                {
                    Vec3 mn = tr.positions[0].value, mx = tr.positions[0].value;
                    for (const auto& k : tr.positions)
                    {
                        mn.x = (std::min)(mn.x, k.value.x); mn.y = (std::min)(mn.y, k.value.y); mn.z = (std::min)(mn.z, k.value.z);
                        mx.x = (std::max)(mx.x, k.value.x); mx.y = (std::max)(mx.y, k.value.y); mx.z = (std::max)(mx.z, k.value.z);
                    }
                    ct.posMin    = mn;
                    ct.posExtent = mx - mn;
                    std::vector<CompressedPosKey> qk(tr.positions.size());
                    for (usize i = 0; i < tr.positions.size(); ++i)
                        qk[i] = packPosKey(tr.positions[i].time, dur, tr.positions[i].value, ct.posMin, ct.posExtent);

                    ct.posOffset = static_cast<u32>(cd.positions.size());
                    if (ct.posExtent.length() <= trackTol)
                    {
                        cd.positions.push_back(qk[0]);
                        ct.posCount = 1;
                    }
                    else
                    {
                        std::vector<u8> keep(qk.size(), 0);
                        keep.front() = 1;
                        keep.back()  = 1;
                        reducePosKeysRec(qk, 0, qk.size() - 1, dur, ct.posMin, ct.posExtent, trackTol, keep);
                        for (usize i = 0; i < qk.size(); ++i) if (keep[i]) cd.positions.push_back(qk[i]);
                        ct.posCount = static_cast<u32>(cd.positions.size()) - ct.posOffset;
                    }
                }

                // Rotations
                if (!tr.rotations.empty())
                {
                    std::vector<CompressedQuatKey> qk(tr.rotations.size());
                    for (usize i = 0; i < tr.rotations.size(); ++i)
                    {
                        qk[i].time = packTimeU16(tr.rotations[i].time, dur);
                        packQuatSmallestThree(tr.rotations[i].value, qk[i].a, qk[i].b, qk[i].c);
                    }

                    // Constant-track check against first key
                    const Quat q0 = unpackQuatSmallestThree(qk[0].a, qk[0].b, qk[0].c);
                    f32 maxDev = 0.0f;
                    for (usize i = 1; i < qk.size(); ++i)
                    {
                        const Quat qi = unpackQuatSmallestThree(qk[i].a, qk[i].b, qk[i].c);
                        maxDev = (std::max)(maxDev, reach * quatAngleRad(q0, qi));
                    }

                    ct.rotOffset = static_cast<u32>(cd.rotations.size());
                    if (maxDev <= trackTol)
                    {
                        cd.rotations.push_back(qk[0]);
                        ct.rotCount = 1;
                    }
                    else
                    {
                        std::vector<u8> keep(qk.size(), 0);
                        keep.front() = 1;
                        keep.back()  = 1;
                        reduceQuatKeysRec(qk, 0, qk.size() - 1, dur, reach, trackTol, keep);
                        for (usize i = 0; i < qk.size(); ++i) if (keep[i]) cd.rotations.push_back(qk[i]);
                        ct.rotCount = static_cast<u32>(cd.rotations.size()) - ct.rotOffset;
                    }
                }

                // Scales
                if (!tr.scales.empty())
                {
                    Vec3 mn = tr.scales[0].value, mx = tr.scales[0].value;
                    for (const auto& k : tr.scales)
                    {
                        mn.x = (std::min)(mn.x, k.value.x); mn.y = (std::min)(mn.y, k.value.y); mn.z = (std::min)(mn.z, k.value.z);
                        mx.x = (std::max)(mx.x, k.value.x); mx.y = (std::max)(mx.y, k.value.y); mx.z = (std::max)(mx.z, k.value.z);
                    }
                    ct.scaleMin    = mn;
                    ct.scaleExtent = mx - mn;
                    const f32 scaleTol = trackTol / (std::max)(reach, 0.25f);
                    std::vector<CompressedPosKey> qk(tr.scales.size());
                    for (usize i = 0; i < tr.scales.size(); ++i)
                        qk[i] = packPosKey(tr.scales[i].time, dur, tr.scales[i].value, ct.scaleMin, ct.scaleExtent);

                    ct.scaleOffset = static_cast<u32>(cd.scales.size());
                    if (ct.scaleExtent.length() <= scaleTol)
                    {
                        cd.scales.push_back(qk[0]);
                        ct.scaleCount = 1;
                    }
                    else
                    {
                        std::vector<u8> keep(qk.size(), 0);
                        keep.front() = 1;
                        keep.back()  = 1;
                        reducePosKeysRec(qk, 0, qk.size() - 1, dur, ct.scaleMin, ct.scaleExtent, scaleTol, keep);
                        for (usize i = 0; i < qk.size(); ++i) if (keep[i]) cd.scales.push_back(qk[i]);
                        ct.scaleCount = static_cast<u32>(cd.scales.size()) - ct.scaleOffset;
                    }
                }

                cd.tracks.push_back(std::move(ct));
            }
            return cd;
        };

        auto measureMaxError = [&](const CompressedClipData& cd) -> f32 {
            if (skel && !skel->bones.empty())
            {
                // Measure exact worst-case model-space joint position error across dense timestamps.
                AnimClipAsset origView = clip;
                origView.compressed.valid = false;
                AnimClipAsset compView = clip;
                compView.compressed = cd;

                const u32 samples = std::clamp(static_cast<u32>(std::ceil(dur * (std::max)(clip.frameRate, 30.0f) * 2.0f)), 16u, 240u);
                Pose pOrig, pComp;
                std::vector<Mat4> mOrig, mComp;
                f32 maxErr = 0.0f;
                for (u32 s = 0; s <= samples; ++s)
                {
                    const f32 t = (s == samples) ? dur * (clip.looping ? 0.9999f : 1.0f) : dur * (static_cast<f32>(s) / static_cast<f32>(samples));
                    sampleClipFast(*skel, origView, t, pOrig, nullptr);
                    sampleClipFast(*skel, compView, t, pComp, nullptr);
                    computeModelMatrices(*skel, pOrig, mOrig);
                    computeModelMatrices(*skel, pComp, mComp);
                    for (usize b = 0; b < mOrig.size(); ++b)
                    {
                        const f32 err = (mOrig[b].getTranslation() - mComp[b].getTranslation()).length();
                        maxErr = (std::max)(maxErr, err);
                    }
                }
                return maxErr;
            }
            // No skeleton provided: estimate error from track deviations using 1.0 m reach.
            f32 maxErr = 0.0f;
            for (usize ti = 0; ti < clip.tracks.size() && ti < cd.tracks.size(); ++ti)
            {
                const BoneTrack& raw = clip.tracks[ti];
                const CompressedTrack& ct = cd.tracks[ti];
                for (const auto& k : raw.positions)
                {
                    const Vec3 v = sampleCompressedPosHinted(cd.positions.data() + ct.posOffset, ct.posCount, dur, ct.posMin, ct.posExtent, k.time, k.value, nullptr);
                    maxErr = (std::max)(maxErr, (v - k.value).length());
                }
                for (const auto& k : raw.rotations)
                {
                    const Quat q = sampleCompressedQuatHinted(cd.rotations.data() + ct.rotOffset, ct.rotCount, dur, k.time, k.value, nullptr);
                    maxErr = (std::max)(maxErr, quatAngleRad(q, k.value));
                }
            }
            return maxErr;
        };

        f32 scaleFactor = 0.70f;
        CompressedClipData best{};
        f32 bestErr = 1e9f;
        for (i32 round = 0; round < 6; ++round)
        {
            CompressedClipData candidate = buildCompressed(scaleFactor);
            const f32 err = measureMaxError(candidate);
            candidate.maxErrorMeters = err;
            best = std::move(candidate);
            bestErr = err;
            if (err <= tol) break;
            scaleFactor *= 0.40f;
        }

        clip.compressed = std::move(best);
        rep.maxErrorMeters = bestErr;
        rep.keysAfter = static_cast<u32>(clip.compressed.positions.size() + clip.compressed.rotations.size() + clip.compressed.scales.size());
        rep.compressedBytes = serializeAnimClip(clip).size();
        rep.ratio = rep.compressedBytes > 0 ? static_cast<f32>(rep.uncompressedBytes) / static_cast<f32>(rep.compressedBytes) : 1.0f;
        return rep;
    }

    // =================================================================================
    // .achanim binary serialization (versioned)
    // =================================================================================
    namespace  // T22.2: the keys as they were set
    {
        template <typename T> void writeKeys(BinWriter& w, const content::ClipSource::Keys<T>& keys)
        {
            w.writePod(static_cast<u32>(keys.size()));
            for (const auto& k : keys) { w.writePod(k.frame); w.writePod(k.value); w.writePod(static_cast<u8>(k.ease)); }
        }
        template <typename T> bool readKeys(BinReader& r, content::ClipSource::Keys<T>& keys)
        {
            u32 n = 0;
            if (!r.readPod(n) || !r.fits(n, sizeof(i32) + sizeof(T) + 1)) return false;
            keys.resize(n);
            i32 before = -1;
            for (auto& k : keys)
            {
                u8 ease = 0;
                if (!r.readPod(k.frame) || !r.readPod(k.value) || !r.readPod(ease) || k.frame <= before || ease > static_cast<u8>(content::KeyEase::Hold)) return false;
                before = k.frame;
                k.ease = static_cast<content::KeyEase>(ease);
            }
            return true;
        }
        void writeSource(BinWriter& w, const content::ClipSource& s)
        {
            w.writePod(s.frames); w.writePod(s.rate); w.writePod(static_cast<u8>(s.looping)); w.writePod(static_cast<u8>(s.rootMotion)); w.writeStr(s.rootBone); w.writePod(s.travel);
            w.writePod(static_cast<u32>(s.bones.size()));
            for (const auto& b : s.bones) { w.writeStr(b.name); writeKeys(w, b.positions); writeKeys(w, b.rotations); writeKeys(w, b.scales); }
            for (const auto* rows : { &s.morphs, &s.curves })
            {
                w.writePod(static_cast<u32>(rows->size()));
                for (const auto& n : *rows) { w.writeStr(n.name); writeKeys(w, n.keys); }
            }
            w.writePod(static_cast<u32>(s.events.size()));
            for (const auto& e : s.events) { w.writePod(e.frame); w.writeStr(e.name); w.writePod(e.value); }
            w.writePod(static_cast<u32>(s.handles.size()));
            for (const auto& h : s.handles)
            {
                w.writeStr(h.name); w.writeStr(h.upper); w.writeStr(h.middle); w.writeStr(h.follows); w.writePod(h.straight);
                writeKeys(w, h.hold); writeKeys(w, h.places); writeKeys(w, h.turns); writeKeys(w, h.bends);
            }
        }
        bool readSource(BinReader& r, content::ClipSource& s)
        {
            u8 looping = 0, rootMotion = 0;
            u32 n = 0;
            if (!r.readPod(s.frames) || !r.readPod(s.rate) || !r.readPod(looping) || !r.readPod(rootMotion) || !r.readStr(s.rootBone) || !r.readPod(s.travel)) return false;
            if (s.frames < 1 || !(s.rate >= 1.0f)) return false;
            s.looping = looping != 0;
            s.rootMotion = rootMotion != 0;
            if (!r.readPod(n) || !r.fits(n, 4 * sizeof(u32))) return false;
            s.bones.resize(n);
            for (auto& b : s.bones) if (!r.readStr(b.name) || !readKeys(r, b.positions) || !readKeys(r, b.rotations) || !readKeys(r, b.scales)) return false;
            for (auto* rows : { &s.morphs, &s.curves })
            {
                if (!r.readPod(n) || !r.fits(n, 2 * sizeof(u32))) return false;
                rows->resize(n);
                for (auto& x : *rows) if (!r.readStr(x.name) || !readKeys(r, x.keys)) return false;
            }
            if (!r.readPod(n) || !r.fits(n, 3 * sizeof(u32))) return false;
            s.events.resize(n);
            for (auto& e : s.events) if (!r.readPod(e.frame) || !r.readStr(e.name) || !r.readPod(e.value)) return false;
            if (!r.readPod(n) || !r.fits(n, 8 * sizeof(u32) + sizeof(Vec3))) return false;
            s.handles.resize(n);
            for (auto& h : s.handles)
                if (!r.readStr(h.name) || !r.readStr(h.upper) || !r.readStr(h.middle) || !r.readStr(h.follows) || !r.readPod(h.straight) ||
                    !readKeys(r, h.hold) || !readKeys(r, h.places) || !readKeys(r, h.turns) || !readKeys(r, h.bends)) return false;
            return true;
        }
    }

    std::vector<u8> serializeAnimClip(const AnimClipAsset& clip)
    {
        BinWriter w;
        w.writePod(kAchAnimMagic);
        w.writePod(clip.source ? kAchAnimVersionSource : kAchAnimVersion);
        u32 flags = 0;
        if (clip.looping)          flags |= (1u << 0);
        if (clip.rootMotion)       flags |= (1u << 1);
        if (clip.rootMotionY)      flags |= (1u << 2);
        if (clip.compressed.valid) flags |= (1u << 3);
        w.writePod(flags);
        w.writePod(clip.duration);
        w.writePod(clip.frameRate);
        w.writeStr(clip.name);
        w.writeStr(clip.rootBone);

        if (clip.compressed.valid)
        {
            const CompressedClipData& cd = clip.compressed;
            w.writePod(cd.uncompressedBytes);
            w.writePod(cd.maxErrorMeters);
            w.writePod(static_cast<u32>(cd.tracks.size()));
            for (const CompressedTrack& t : cd.tracks)
            {
                w.writePod(t.boneIndex);
                w.writeStr(t.boneName);
                w.writePod(t.posMin);    w.writePod(t.posExtent);
                w.writePod(t.scaleMin);  w.writePod(t.scaleExtent);
                w.writePod(t.posOffset); w.writePod(t.posCount);
                w.writePod(t.rotOffset); w.writePod(t.rotCount);
                w.writePod(t.scaleOffset); w.writePod(t.scaleCount);
            }
            w.writePod(static_cast<u32>(cd.positions.size()));
            if (!cd.positions.empty()) w.writeBytes(cd.positions.data(), cd.positions.size() * sizeof(CompressedPosKey));
            w.writePod(static_cast<u32>(cd.rotations.size()));
            if (!cd.rotations.empty()) w.writeBytes(cd.rotations.data(), cd.rotations.size() * sizeof(CompressedQuatKey));
            w.writePod(static_cast<u32>(cd.scales.size()));
            if (!cd.scales.empty()) w.writeBytes(cd.scales.data(), cd.scales.size() * sizeof(CompressedPosKey));
        }
        else
        {
            w.writePod(static_cast<u32>(clip.tracks.size()));
            for (const BoneTrack& t : clip.tracks)
            {
                w.writePod(t.boneIndex);
                w.writeStr(t.boneName);
                const u32 pc = static_cast<u32>(t.positions.size());
                const u32 rc = static_cast<u32>(t.rotations.size());
                const u32 sc = static_cast<u32>(t.scales.size());
                w.writePod(pc); if (pc) w.writeBytes(t.positions.data(), pc * sizeof(KeyframeVec3));
                w.writePod(rc); if (rc) w.writeBytes(t.rotations.data(), rc * sizeof(KeyframeQuat));
                w.writePod(sc); if (sc) w.writeBytes(t.scales.data(), sc * sizeof(KeyframeVec3));
            }
        }

        // Float curves
        w.writePod(static_cast<u32>(clip.curves.size()));
        for (const FloatCurve& c : clip.curves)
        {
            w.writeStr(c.name);
            w.writePod(static_cast<u32>(c.keys.size()));
            if (!c.keys.empty()) w.writeBytes(c.keys.data(), c.keys.size() * sizeof(KeyframeF32));
        }

        // Morph tracks
        w.writePod(static_cast<u32>(clip.morphs.size()));
        for (const MorphTrack& m : clip.morphs)
        {
            w.writeStr(m.name);
            w.writePod(static_cast<u32>(m.keys.size()));
            if (!m.keys.empty()) w.writeBytes(m.keys.data(), m.keys.size() * sizeof(KeyframeF32));
        }

        // Events
        w.writePod(static_cast<u32>(clip.events.size()));
        for (const AnimEvent& ev : clip.events)
        {
            w.writePod(ev.time);
            w.writeStr(ev.name);
            w.writePod(ev.value);
        }
        if (clip.source) writeSource(w, *clip.source);

        return std::move(w.buf);
    }

    bool deserializeAnimClip(const u8* data, usize size, AnimClipAsset& outClip)
    {
        BinReader r{ data, size, 0 };
        u32 magic = 0, version = 0, flags = 0;
        AnimClipAsset clip{};
        if (!r.readPod(magic) || magic != kAchAnimMagic || !r.readPod(version) || (version != kAchAnimVersion && version != kAchAnimVersionSource) ||
            !r.readPod(flags) || !r.readPod(clip.duration) || !r.readPod(clip.frameRate) ||
            !r.readStr(clip.name) || !r.readStr(clip.rootBone))
            return false;

        clip.looping     = (flags & (1u << 0)) != 0;
        clip.rootMotion  = (flags & (1u << 1)) != 0;
        clip.rootMotionY = (flags & (1u << 2)) != 0;
        const bool compressed = (flags & (1u << 3)) != 0;

        if (compressed)
        {
            CompressedClipData& cd = clip.compressed;
            cd.valid = true;
            u32 trackCount = 0;
            if (!r.readPod(cd.uncompressedBytes) || !r.readPod(cd.maxErrorMeters) || !r.readPod(trackCount)) return false;
            if (!r.fits(trackCount, sizeof(i32) + sizeof(u32))) return false;
            cd.tracks.resize(trackCount);
            for (CompressedTrack& t : cd.tracks)
            {
                if (!r.readPod(t.boneIndex) || !r.readStr(t.boneName) ||
                    !r.readPod(t.posMin) || !r.readPod(t.posExtent) ||
                    !r.readPod(t.scaleMin) || !r.readPod(t.scaleExtent) ||
                    !r.readPod(t.posOffset) || !r.readPod(t.posCount) ||
                    !r.readPod(t.rotOffset) || !r.readPod(t.rotCount) ||
                    !r.readPod(t.scaleOffset) || !r.readPod(t.scaleCount))
                    return false;
            }
            u32 pc = 0, rc = 0, sc = 0;
            if (!r.readPod(pc) || !r.fits(pc, sizeof(CompressedPosKey))) return false;
            cd.positions.resize(pc);
            if (pc && !r.readBytes(cd.positions.data(), pc * sizeof(CompressedPosKey))) return false;
            if (!r.readPod(rc) || !r.fits(rc, sizeof(CompressedQuatKey))) return false;
            cd.rotations.resize(rc);
            if (rc && !r.readBytes(cd.rotations.data(), rc * sizeof(CompressedQuatKey))) return false;
            if (!r.readPod(sc) || !r.fits(sc, sizeof(CompressedPosKey))) return false;
            cd.scales.resize(sc);
            if (sc && !r.readBytes(cd.scales.data(), sc * sizeof(CompressedPosKey))) return false;

            // Validate track slices against pool sizes
            for (const CompressedTrack& t : cd.tracks)
            {
                if (static_cast<u64>(t.posOffset) + t.posCount > cd.positions.size()) return false;
                if (static_cast<u64>(t.rotOffset) + t.rotCount > cd.rotations.size()) return false;
                if (static_cast<u64>(t.scaleOffset) + t.scaleCount > cd.scales.size()) return false;
            }
        }
        else
        {
            u32 tCount = 0;
            if (!r.readPod(tCount) || !r.fits(tCount, sizeof(i32) + 4 * sizeof(u32))) return false;
            clip.tracks.resize(tCount);
            for (BoneTrack& t : clip.tracks)
            {
                u32 pc = 0, rc = 0, sc = 0;
                if (!r.readPod(t.boneIndex) || !r.readStr(t.boneName)) return false;
                if (!r.readPod(pc) || !r.fits(pc, sizeof(KeyframeVec3))) return false;
                t.positions.resize(pc);
                if (pc && !r.readBytes(t.positions.data(), pc * sizeof(KeyframeVec3))) return false;
                if (!r.readPod(rc) || !r.fits(rc, sizeof(KeyframeQuat))) return false;
                t.rotations.resize(rc);
                if (rc && !r.readBytes(t.rotations.data(), rc * sizeof(KeyframeQuat))) return false;
                if (!r.readPod(sc) || !r.fits(sc, sizeof(KeyframeVec3))) return false;
                t.scales.resize(sc);
                if (sc && !r.readBytes(t.scales.data(), sc * sizeof(KeyframeVec3))) return false;
            }
        }

        u32 curveCount = 0;
        if (!r.readPod(curveCount) || !r.fits(curveCount, 2 * sizeof(u32))) return false;
        clip.curves.resize(curveCount);
        for (FloatCurve& c : clip.curves)
        {
            u32 n = 0;
            if (!r.readStr(c.name) || !r.readPod(n) || !r.fits(n, sizeof(KeyframeF32))) return false;
            c.hash = morphHash(c.name);
            c.keys.resize(n);
            if (n && !r.readBytes(c.keys.data(), n * sizeof(KeyframeF32))) return false;
        }

        u32 morphCount = 0;
        if (!r.readPod(morphCount) || !r.fits(morphCount, 2 * sizeof(u32))) return false;
        clip.morphs.resize(morphCount);
        for (MorphTrack& m : clip.morphs)
        {
            u32 n = 0;
            if (!r.readStr(m.name) || !r.readPod(n) || !r.fits(n, sizeof(KeyframeF32))) return false;
            m.hash = morphHash(m.name);
            m.keys.resize(n);
            if (n && !r.readBytes(m.keys.data(), n * sizeof(KeyframeF32))) return false;
        }

        u32 evCount = 0;
        if (!r.readPod(evCount) || !r.fits(evCount, sizeof(f32) * 2 + sizeof(u32))) return false;
        clip.events.resize(evCount);
        for (AnimEvent& ev : clip.events)
        {
            if (!r.readPod(ev.time) || !r.readStr(ev.name) || !r.readPod(ev.value)) return false;
        }
        if (version == kAchAnimVersionSource)
        {
            auto source = std::make_shared<content::ClipSource>();
            if (!readSource(r, *source)) return false;
            clip.source = std::move(source);
        }

        outClip = std::move(clip);
        return true;
    }

    bool saveAnimClipFile(const std::string& diskPath, const AnimClipAsset& clip)
    {
        std::error_code ec;
        const std::filesystem::path p(diskPath);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        const std::vector<u8> bytes = serializeAnimClip(clip);
        std::ofstream f(diskPath, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return f.good();
    }

    bool loadAnimClipFromDisk(const std::string& diskPath, AnimClipAsset& outClip)
    {
        std::ifstream f(diskPath, std::ios::binary | std::ios::ate);
        if (!f) return false;
        const auto endPos = f.tellg();
        if (endPos <= 0) return false;
        std::vector<u8> bytes(static_cast<usize>(endPos));
        f.seekg(0);
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!f.good()) return false;
        return deserializeAnimClip(bytes.data(), bytes.size(), outClip);
    }

    u64 loadAnimClipFile(AssetDatabase& assets, const std::string& assetPath)
    {
        const u64 existingId = AssetDatabase::idFromPath(assetPath);
        if (assets.animClip(existingId)) return existingId;

        std::string disk = assetPath;
        std::error_code ec;
        if (!std::filesystem::exists(disk, ec) && std::filesystem::path(assetPath).is_relative())
            disk = assets.contentRoot() + assetPath;
        AnimClipAsset clip{};
        if (!loadAnimClipFromDisk(disk, clip))
        {
            ACH_LOG_WARN("Anim", "Failed to load animation clip '{}'", disk);
            return 0;
        }
        if (clip.name.empty()) clip.name = std::filesystem::path(assetPath).stem().string();
        return assets.addAnimClip(assetPath, std::move(clip));
    }

    // =================================================================================
    // Fast zero-allocation sampling & root motion
    // =================================================================================
    void AnimSampleCursor::bind(const SkeletonAsset& skel, const AnimClipAsset& clip)
    {
        const u32 tCount = clip.compressed.valid ? static_cast<u32>(clip.compressed.tracks.size())
                                                 : static_cast<u32>(clip.tracks.size());
        if (clipId == clip.id && skelId == skel.id && trackCount == tCount && compressed == clip.compressed.valid && revision == clip.revision)
            return;

        clipId        = clip.id;
        skelId        = skel.id;
        trackCount    = tCount;
        revision      = clip.revision;
        compressed    = clip.compressed.valid;
        rootBoneIndex = resolveRootBoneIndex(skel, clip);
        boneMap.resize(tCount);
        posHint.assign(tCount, 0u);
        rotHint.assign(tCount, 0u);
        scaleHint.assign(tCount, 0u);
        morphHint.assign(clip.morphs.size(), 0u);
        curveHint.assign(clip.curves.size(), 0u);

        if (clip.compressed.valid)
        {
            for (u32 i = 0; i < tCount; ++i)
            {
                const CompressedTrack& tr = clip.compressed.tracks[i];
                i32 bi = tr.boneIndex;
                if ((bi < 0 || static_cast<usize>(bi) >= skel.bones.size()) && !tr.boneName.empty())
                    bi = skel.findBone(tr.boneName);
                boneMap[i] = (bi >= 0 && static_cast<usize>(bi) < skel.bones.size()) ? bi : -1;
            }
        }
        else
        {
            for (u32 i = 0; i < tCount; ++i)
            {
                const BoneTrack& tr = clip.tracks[i];
                i32 bi = tr.boneIndex;
                if ((bi < 0 || static_cast<usize>(bi) >= skel.bones.size()) && !tr.boneName.empty())
                    bi = skel.findBone(tr.boneName);
                boneMap[i] = (bi >= 0 && static_cast<usize>(bi) < skel.bones.size()) ? bi : -1;
            }
        }
    }

    f32 sampleFloatCurve(const FloatCurve& curve, f32 time, u32* hint) noexcept
    {
        return sampleF32Hinted(curve.keys, time, 0.0f, hint);
    }

    f32 findCurveValue(const std::vector<std::pair<u32, f32>>& curves, std::string_view name, f32 fallback) noexcept
    {
        const u32 h = morphHash(name);
        for (const auto& [k, v] : curves) if (k == h) return v;
        return fallback;
    }

    void sampleClipFast(const SkeletonAsset& skel, const AnimClipAsset& clip, f32 time, Pose& outPose, AnimSampleCursor* cursor)
    {
        outPose.setRestPose(skel);
        const f32 dur = (std::max)(clip.duration, 1e-4f);
        const f32 t = clip.looping ? std::fmod(std::fmod(time, dur) + dur, dur) : std::clamp(time, 0.0f, dur);
        if (cursor) cursor->bind(skel, clip);

        if (clip.compressed.valid)
        {
            const CompressedClipData& cd = clip.compressed;
            const usize tCount = cd.tracks.size();
            for (usize ti = 0; ti < tCount; ++ti)
            {
                const CompressedTrack& tr = cd.tracks[ti];
                i32 bi = cursor ? cursor->boneMap[ti] : tr.boneIndex;
                if (!cursor && (bi < 0 || static_cast<usize>(bi) >= skel.bones.size()) && !tr.boneName.empty())
                    bi = skel.findBone(tr.boneName);
                if (bi < 0 || static_cast<usize>(bi) >= skel.bones.size()) continue;
                const usize idx = static_cast<usize>(bi);
                if (tr.posCount > 0)
                    outPose.positions[idx] = sampleCompressedPosHinted(cd.positions.data() + tr.posOffset, tr.posCount, dur,
                                                                       tr.posMin, tr.posExtent, t, outPose.positions[idx],
                                                                       cursor ? &cursor->posHint[ti] : nullptr);
                if (tr.rotCount > 0)
                    outPose.rotations[idx] = sampleCompressedQuatHinted(cd.rotations.data() + tr.rotOffset, tr.rotCount, dur,
                                                                        t, outPose.rotations[idx],
                                                                        cursor ? &cursor->rotHint[ti] : nullptr);
                if (tr.scaleCount > 0)
                    outPose.scales[idx] = sampleCompressedPosHinted(cd.scales.data() + tr.scaleOffset, tr.scaleCount, dur,
                                                                    tr.scaleMin, tr.scaleExtent, t, outPose.scales[idx],
                                                                    cursor ? &cursor->scaleHint[ti] : nullptr);
            }
        }
        else
        {
            const usize tCount = clip.tracks.size();
            for (usize ti = 0; ti < tCount; ++ti)
            {
                const BoneTrack& tr = clip.tracks[ti];
                i32 bi = cursor ? cursor->boneMap[ti] : tr.boneIndex;
                if (!cursor && (bi < 0 || static_cast<usize>(bi) >= skel.bones.size()) && !tr.boneName.empty())
                    bi = skel.findBone(tr.boneName);
                if (bi < 0 || static_cast<usize>(bi) >= skel.bones.size()) continue;
                const usize idx = static_cast<usize>(bi);
                if (!tr.positions.empty())
                    outPose.positions[idx] = sampleVec3Hinted(tr.positions, t, outPose.positions[idx], cursor ? &cursor->posHint[ti] : nullptr);
                if (!tr.rotations.empty())
                    outPose.rotations[idx] = sampleQuatHinted(tr.rotations, t, outPose.rotations[idx], cursor ? &cursor->rotHint[ti] : nullptr);
                if (!tr.scales.empty())
                    outPose.scales[idx] = sampleVec3Hinted(tr.scales, t, outPose.scales[idx], cursor ? &cursor->scaleHint[ti] : nullptr);
            }
        }

        // Morph targets
        if (!clip.morphs.empty())
        {
            outPose.morphs.reserve(clip.morphs.size());
            for (usize mi = 0; mi < clip.morphs.size(); ++mi)
            {
                const MorphTrack& tr = clip.morphs[mi];
                if (tr.keys.empty()) continue;
                const f32 w = sampleF32Hinted(tr.keys, t, 0.0f, (cursor && mi < cursor->morphHint.size()) ? &cursor->morphHint[mi] : nullptr);
                outPose.morphs.emplace_back(tr.hash ? tr.hash : morphHash(tr.name), w);
            }
        }

        // Float curves
        if (!clip.curves.empty())
        {
            outPose.curves.reserve(clip.curves.size());
            for (usize ci = 0; ci < clip.curves.size(); ++ci)
            {
                const FloatCurve& c = clip.curves[ci];
                if (c.keys.empty()) continue;
                const f32 v = sampleF32Hinted(c.keys, t, 0.0f, (cursor && ci < cursor->curveHint.size()) ? &cursor->curveHint[ci] : nullptr);
                outPose.curves.emplace_back(c.hash ? c.hash : morphHash(c.name), v);
            }
        }
    }

    RootMotionDelta extractRootMotion(const SkeletonAsset& skel, const AnimClipAsset& clip,
                                      f32 prevTime, f32 currTime, AnimSampleCursor* cursor)
    {
        RootMotionDelta out{};
        if (!clip.rootMotion || std::abs(currTime - prevTime) < 1e-8f) return out;
        if (cursor) cursor->bind(skel, clip);
        const f32 dur = (std::max)(clip.duration, 1e-4f);

        auto segment = [&](f32 tA, f32 tB) -> RootMotionDelta {
            RootMotionDelta seg{};
            if (std::abs(tB - tA) < 1e-8f) { seg.valid = true; return seg; }
            Vec3 pA{}, pB{};
            Quat yA = Quat::identity(), yB = Quat::identity();
            sampleRootAt(skel, clip, tA, cursor, pA, yA);
            sampleRootAt(skel, clip, tB, cursor, pB, yB);
            Vec3 dp = pB - pA;
            if (!clip.rootMotionY) dp.y = 0.0f;
            seg.translation = yA.conjugate().rotate(dp);
            seg.rotation    = canonicalQuat(yA.conjugate() * yB);
            seg.valid       = true;
            return seg;
        };

        if (!clip.looping)
        {
            const f32 t0 = std::clamp(prevTime, 0.0f, dur);
            const f32 t1 = std::clamp(currTime, 0.0f, dur);
            return segment(t0, t1);
        }

        if (currTime >= prevTime)
        {
            const f64 loop0 = std::floor(static_cast<f64>(prevTime) / static_cast<f64>(dur));
            const f64 loop1 = std::floor(static_cast<f64>(currTime) / static_cast<f64>(dur));
            const f32 u0 = static_cast<f32>(static_cast<f64>(prevTime) - loop0 * static_cast<f64>(dur));
            const f32 u1 = static_cast<f32>(static_cast<f64>(currTime) - loop1 * static_cast<f64>(dur));
            const i64 wraps = static_cast<i64>(loop1 - loop0);
            if (wraps == 0)
            {
                return segment(u0, u1);
            }
            composeRootMotion(out, segment(u0, dur));
            if (wraps > 1)
            {
                const RootMotionDelta oneLoop = segment(0.0f, dur);
                for (i64 k = 1; k < wraps; ++k) composeRootMotion(out, oneLoop);
            }
            if (u1 > 1e-7f) composeRootMotion(out, segment(0.0f, u1));
            out.valid = true;
            return out;
        }

        // Reverse playback (currTime < prevTime)
        const RootMotionDelta fwd = extractRootMotion(skel, clip, currTime, prevTime, cursor);
        if (!fwd.valid) return out;
        out.rotation    = canonicalQuat(fwd.rotation.conjugate());
        out.translation = -out.rotation.rotate(fwd.translation);
        out.valid       = true;
        return out;
    }

    void stripRootMotionFromPose(const SkeletonAsset& skel, const AnimClipAsset& clip,
                                 Pose& pose, AnimSampleCursor* cursor)
    {
        if (!clip.rootMotion) return;
        const i32 rootIdx = cursor ? cursor->rootBoneIndex : resolveRootBoneIndex(skel, clip);
        if (rootIdx < 0 || static_cast<usize>(rootIdx) >= pose.boneCount()) return;

        Vec3 p0{};
        Quat y0 = Quat::identity();
        sampleRootAt(skel, clip, 0.0f, cursor, p0, y0);
        const usize r = static_cast<usize>(rootIdx);
        pose.positions[r].x = p0.x;
        pose.positions[r].z = p0.z;
        if (clip.rootMotionY) pose.positions[r].y = p0.y;
        const Quat yT = extractYawQuat(pose.rotations[r]);
        pose.rotations[r] = (y0 * yT.conjugate() * pose.rotations[r]).normalized();
    }

    // =================================================================================
    // Named reusable BoneMasks & override / additive pose blending
    // =================================================================================
    BoneMask BoneMask::fromBranch(std::string maskName, std::string rootBone, f32 weight)
    {
        BoneMask m;
        m.name = std::move(maskName);
        if (rootBone.empty()) m.defaultWeight = weight;
        else m.branches.emplace_back(std::move(rootBone), weight);
        return m;
    }

    void BoneMask::resolve(const SkeletonAsset& skel, std::vector<f32>& outWeights) const
    {
        const usize n = skel.bones.size();
        outWeights.assign(n, defaultWeight);

        // Apply branch weights ("this bone and all below")
        if (!branches.empty())
        {
            thread_local std::vector<f32> branchHit;
            branchHit.assign(n, -1.0f);
            for (const auto& [bName, w] : branches)
            {
                const i32 bi = skel.findBone(bName);
                if (bi >= 0 && static_cast<usize>(bi) < n) branchHit[static_cast<usize>(bi)] = w;
            }
            for (usize i = 0; i < n; ++i)  // parents precede children in Acheron skeletons
            {
                if (branchHit[i] < 0.0f)
                {
                    const i32 p = skel.bones[i].parentIndex;
                    if (p >= 0 && static_cast<usize>(p) < i && branchHit[static_cast<usize>(p)] >= 0.0f)
                        branchHit[i] = branchHit[static_cast<usize>(p)];
                }
                if (branchHit[i] >= 0.0f) outWeights[i] = std::clamp(branchHit[i], 0.0f, 1.0f);
            }
        }

        // Apply explicit per-bone weight overrides
        for (const auto& [bName, w] : boneWeights)
        {
            const i32 bi = skel.findBone(bName);
            if (bi >= 0 && static_cast<usize>(bi) < n) outWeights[static_cast<usize>(bi)] = std::clamp(w, 0.0f, 1.0f);
        }
    }

    void registerBoneMask(BoneMask mask)
    {
        if (mask.name.empty()) return;
        std::lock_guard lock(g_maskMutex);
        ensureBuiltinMasksLocked();
        const std::string name = mask.name;
        g_boneMasks[name] = std::move(mask);
        g_maskVersion.fetch_add(1, std::memory_order_relaxed);
    }

    void setSkeletonMasks(u64 skeleton, std::vector<BoneMask> masks)
    {
        std::lock_guard lock(g_maskMutex);
        if (masks.empty()) g_skeletonMasks.erase(skeleton); else g_skeletonMasks[skeleton] = std::move(masks);
        g_maskVersion.fetch_add(1, std::memory_order_relaxed);
    }

    u32 boneMaskVersion() noexcept { return g_maskVersion.load(std::memory_order_relaxed); }

    const BoneMask* findBoneMask(std::string_view name)
    {
        std::lock_guard lock(g_maskMutex);
        ensureBuiltinMasksLocked();
        const auto it = g_boneMasks.find(std::string(name));
        return it != g_boneMasks.end() ? &it->second : nullptr;
    }

    void resolveMaskWeights(const SkeletonAsset& skel, std::string_view maskName, i32 fallbackBone, std::vector<f32>& outWeights)
    {
        const usize n = skel.bones.size();
        if (!maskName.empty())
        {
            // Look up registered BoneMask by name first
            {
                std::lock_guard lock(g_maskMutex);
                ensureBuiltinMasksLocked();
                if (const auto own = g_skeletonMasks.find(skel.id); own != g_skeletonMasks.end())
                    for (const BoneMask& m : own->second) if (m.name == maskName) { m.resolve(skel, outWeights); return; }
                const auto it = g_boneMasks.find(std::string(maskName));
                if (it != g_boneMasks.end())
                {
                    it->second.resolve(skel, outWeights);
                    return;
                }
            }
            // Fallback: treat maskName as a raw bone name ("this bone and all below")
            const i32 bi = skel.findBone(maskName);
            if (bi >= 0) fallbackBone = bi;
        }

        outWeights.assign(n, fallbackBone < 0 ? 1.0f : 0.0f);
        if (fallbackBone >= 0 && static_cast<usize>(fallbackBone) < n)
        {
            for (usize i = 0; i < n; ++i)
            {
                const i32 p = skel.bones[i].parentIndex;
                if (static_cast<i32>(i) == fallbackBone || (p >= 0 && static_cast<usize>(p) < i && outWeights[static_cast<usize>(p)] > 0.0f))
                    outWeights[i] = 1.0f;
            }
        }
    }

    void blendPoseMasked(Pose& base, const Pose& over, const std::vector<f32>& maskWeights, f32 layerWeight)
    {
        layerWeight = std::clamp(layerWeight, 0.0f, 1.0f);
        if (layerWeight <= 1e-6f) return;
        const usize n = (std::min)({ base.boneCount(), over.boneCount(), maskWeights.size() });
        for (usize i = 0; i < n; ++i)
        {
            const f32 w = layerWeight * maskWeights[i];
            if (w <= 1e-6f) continue;
            if (w >= 0.999999f)
            {
                base.positions[i] = over.positions[i];
                base.rotations[i] = over.rotations[i];
                base.scales[i]    = over.scales[i];
            }
            else
            {
                base.positions[i] = Vec3::lerp(base.positions[i], over.positions[i], w);
                base.rotations[i] = Quat::slerp(base.rotations[i], over.rotations[i], w);
                base.scales[i]    = Vec3::lerp(base.scales[i], over.scales[i], w);
            }
        }
        mergeCurves(base.morphs, over.morphs, layerWeight, false);
        mergeCurves(base.curves, over.curves, layerWeight, false);
    }

    void applyAdditivePose(Pose& base, const Pose& additive, const Pose& reference,
                           const std::vector<f32>& maskWeights, f32 layerWeight)
    {
        layerWeight = std::clamp(layerWeight, 0.0f, 1.0f);
        if (layerWeight <= 1e-6f) return;
        const usize n = (std::min)({ base.boneCount(), additive.boneCount(), reference.boneCount(), maskWeights.size() });
        for (usize i = 0; i < n; ++i)
        {
            const f32 w = layerWeight * maskWeights[i];
            if (w <= 1e-6f) continue;
            base.positions[i] += (additive.positions[i] - reference.positions[i]) * w;
            const Quat deltaQ = canonicalQuat(reference.rotations[i].conjugate() * additive.rotations[i]);
            const Quat weightedQ = (w >= 0.999999f) ? deltaQ : Quat::slerp(Quat::identity(), deltaQ, w);
            base.rotations[i] = (base.rotations[i] * weightedQ).normalized();
            base.scales[i] += (additive.scales[i] - reference.scales[i]) * w;
        }
        mergeCurves(base.morphs, additive.morphs, layerWeight, true, &reference.morphs);
        mergeCurves(base.curves, additive.curves, layerWeight, true, &reference.curves);
    }

    // =================================================================================
    // Bollo (GDC 2018) Inertial Blending
    // =================================================================================
    void setInertialBlendingEnabled(bool enabled) noexcept { g_inertialBlendingEnabled.store(enabled, std::memory_order_relaxed); }
    bool inertialBlendingEnabled() noexcept { return g_inertialBlendingEnabled.load(std::memory_order_relaxed); }

    void InertialScalar::init(f32 offset, f32 velocity, f32 blendDuration) noexcept
    {
        if (blendDuration <= 1e-4f || (std::abs(offset) < 1e-6f && std::abs(velocity) < 1e-6f))
        {
            x0 = v0 = a0 = A = B = C = duration = 0.0f;
            return;
        }
        x0 = offset;
        v0 = velocity;
        duration = blendDuration;

        // Bollo GDC 2018 overshoot prevention: when moving toward zero, shorten duration so x(t) never crosses zero.
        if (x0 * v0 < 0.0f && std::abs(v0) > 1e-5f)
        {
            const f32 maxDur = -5.0f * x0 / v0;
            if (maxDur < duration) duration = (std::max)(maxDur, 1e-3f);
        }

        const f32 t1 = duration;
        const f32 t2 = t1 * t1;
        const f32 t3 = t2 * t1;
        const f32 t4 = t3 * t1;
        const f32 t5 = t4 * t1;

        a0 = (-8.0f * v0 * t1 - 20.0f * x0) / t2;
        A  = -(a0 * t2 + 6.0f * v0 * t1 + 12.0f * x0) / (2.0f * t5);
        B  =  (3.0f * a0 * t2 + 16.0f * v0 * t1 + 30.0f * x0) / (2.0f * t4);
        C  = -(3.0f * a0 * t2 + 12.0f * v0 * t1 + 20.0f * x0) / (2.0f * t3);
    }

    f32 InertialScalar::evaluate(f32 t) const noexcept
    {
        if (duration <= 0.0f || t >= duration) return 0.0f;
        if (t <= 0.0f) return x0;
        return ((((A * t + B) * t + C) * t + 0.5f * a0) * t + v0) * t + x0;
    }

    void InertialBlendState::start(const Pose& fromNow, const Pose& fromPrev, f32 prevDt,
                                   const Pose& targetNow, const Pose& targetNext, f32 nextDt,
                                   f32 duration)
    {
        const usize n = (std::min)(fromNow.boneCount(), targetNow.boneCount());
        if (n == 0 || duration <= 1e-4f) { reset(); return; }
        bones.resize(n);
        elapsed = 0.0f;
        maxDuration = 0.0f;

        const bool hasPrev = fromPrev.boneCount() == n && prevDt > 1e-5f;
        const bool hasNext = targetNext.boneCount() == n && nextDt > 1e-5f;
        const f32 invPrev = hasPrev ? 1.0f / prevDt : 0.0f;
        const f32 invNext = hasNext ? 1.0f / nextDt : 0.0f;

        for (usize i = 0; i < n; ++i)
        {
            InertialBone& ib = bones[i];

            // Position: x(t) = O(t) - T(t) => x0 = P0 - T0, v0 = P'(0) - T'(0)
            const Vec3 pOff = fromNow.positions[i] - targetNow.positions[i];
            const Vec3 pVelFrom = hasPrev ? (fromNow.positions[i] - fromPrev.positions[i]) * invPrev : Vec3{};
            const Vec3 pVelTo   = hasNext ? (targetNext.positions[i] - targetNow.positions[i]) * invNext : Vec3{};
            const Vec3 pVel     = pVelFrom - pVelTo;

            // Rotation: O(t) = exp(rv(t)) * T(t) => rv0 = log(P0 * T0^-1), w0 = w_from - w_to
            const Vec3 rOff     = quatToRotVec(fromNow.rotations[i] * targetNow.rotations[i].conjugate());
            const Vec3 rVelFrom = hasPrev ? quatToRotVec(fromNow.rotations[i] * fromPrev.rotations[i].conjugate()) * invPrev : Vec3{};
            const Vec3 rVelTo   = hasNext ? quatToRotVec(targetNext.rotations[i] * targetNow.rotations[i].conjugate()) * invNext : Vec3{};
            const Vec3 rVel     = rVelFrom - rVelTo;

            // Scale
            const Vec3 sOff     = fromNow.scales[i] - targetNow.scales[i];
            const Vec3 sVelFrom = hasPrev ? (fromNow.scales[i] - fromPrev.scales[i]) * invPrev : Vec3{};
            const Vec3 sVelTo   = hasNext ? (targetNext.scales[i] - targetNow.scales[i]) * invNext : Vec3{};
            const Vec3 sVel     = sVelFrom - sVelTo;

            for (i32 c = 0; c < 3; ++c)
            {
                ib.pos[c].init(pOff[c], pVel[c], duration);
                ib.rot[c].init(rOff[c], rVel[c], duration);
                ib.scale[c].init(sOff[c], sVel[c], duration);
                maxDuration = (std::max)(maxDuration, ib.pos[c].duration);
                maxDuration = (std::max)(maxDuration, ib.rot[c].duration);
                maxDuration = (std::max)(maxDuration, ib.scale[c].duration);
            }
        }
        active = maxDuration > 1e-5f;
    }

    void InertialBlendState::apply(f32 dt, Pose& pose)
    {
        if (!active) return;
        elapsed += dt;
        if (elapsed >= maxDuration) { active = false; return; }
        const usize n = (std::min)(bones.size(), pose.boneCount());
        const f32 t = elapsed;
        for (usize i = 0; i < n; ++i)
        {
            const InertialBone& ib = bones[i];
            pose.positions[i].x += ib.pos[0].evaluate(t);
            pose.positions[i].y += ib.pos[1].evaluate(t);
            pose.positions[i].z += ib.pos[2].evaluate(t);

            const Vec3 rv{ ib.rot[0].evaluate(t), ib.rot[1].evaluate(t), ib.rot[2].evaluate(t) };
            if (rv.lengthSq() > 1e-12f)
                pose.rotations[i] = (rotVecToQuat(rv) * pose.rotations[i]).normalized();

            pose.scales[i].x += ib.scale[0].evaluate(t);
            pose.scales[i].y += ib.scale[1].evaluate(t);
            pose.scales[i].z += ib.scale[2].evaluate(t);
        }
    }

    // =================================================================================
    // One-shot actions & persistent layers over the running graph
    // =================================================================================
    namespace
    {
        u32 nextLayerId() noexcept
        {
            static std::atomic<u32> counter{ 10000 };
            u32 v = counter.fetch_add(1, std::memory_order_relaxed);
            if (v == 0) v = counter.fetch_add(1, std::memory_order_relaxed);
            return v;
        }
    }

    u32 playOneShot(Scene& scene, AssetDatabase& assets, ecs::EntityId entity, u64 clipId, const OneShotOptions& o)
    {
        if (!assets.animClip(clipId) && !world::loadBuiltinCreature(assets, clipId)) return 0;
        const ecs::EntityId who = world::characterOf(scene, entity);
        const u32 id = nextLayerId();
        bool any = false;
        eachCharacterMesh(scene, who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            const SkeletonAsset* skel = assets.skeleton(s.skeleton.id);
            if (!skel) return;
            AnimLayer l{};
            l.clip         = clipId;
            l.slot         = AnimLayer::OneShot;
            l.id           = id;
            l.rate         = (std::max)(o.rate, 0.0f);
            l.targetWeight = std::clamp(o.weight, 0.0f, 1.0f);
            l.fadeIn       = (std::max)(o.fadeIn, 1e-3f);
            l.fadeOut      = (std::max)(o.fadeOut, 1e-3f);
            l.stays        = o.stays;
            l.blendMode    = static_cast<u8>(o.blendMode);
            l.maskName     = std::string(o.mask);
            l.bone         = (!o.mask.empty() && !findBoneMask(o.mask)) ? skel->findBone(o.mask) : -1;
            for (AnimLayer& old : s.layers) if (old.slot == AnimLayer::OneShot) old.leaving = true;
            s.layers.push_back(std::move(l));
            any = true;
        });
        return any ? id : 0;
    }

    void stopOneShot(Scene& scene, ecs::EntityId entity, f32 fadeOut)
    {
        const ecs::EntityId who = world::characterOf(scene, entity);
        eachCharacterMesh(scene, who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            for (AnimLayer& l : s.layers)
                if (l.slot == AnimLayer::OneShot && !l.leaving) { l.leaving = true; l.fadeOut = (std::max)(fadeOut, 1e-3f); }
        });
    }

    bool isOneShotPlaying(const Scene& scene, ecs::EntityId entity)
    {
        bool playing = false;
        const ecs::EntityId who = world::characterOf(scene, entity);
        eachCharacterMesh(const_cast<Scene&>(scene), who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            for (const AnimLayer& l : s.layers) if (l.slot == AnimLayer::OneShot && !l.leaving) playing = true;
        });
        return playing;
    }

    std::string oneShotPart(const Scene& scene, ecs::EntityId entity)
    {
        std::string part;
        const ecs::EntityId who = world::characterOf(scene, entity);
        eachCharacterMesh(const_cast<Scene&>(scene), who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            if (!part.empty()) return;
            for (const AnimLayer& l : s.layers)
            {
                if (l.slot != AnimLayer::OneShot || l.leaving) continue;
                part = !l.maskName.empty() ? l.maskName : "FullBody";
                return;
            }
        });
        return part;
    }

    f32 oneShotTime(const Scene& scene, ecs::EntityId entity)
    {
        f32 t = -1.0f;
        const ecs::EntityId who = world::characterOf(scene, entity);
        eachCharacterMesh(const_cast<Scene&>(scene), who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            if (t >= 0.0f) return;
            for (const AnimLayer& l : s.layers) if (l.slot == AnimLayer::OneShot && !l.leaving) { t = l.time; return; }
        });
        return t;
    }

    u32 addAnimLayer(Scene& scene, AssetDatabase& assets, ecs::EntityId entity, u64 clipId, const LayerOptions& o)
    {
        if (!assets.animClip(clipId) && !world::loadBuiltinCreature(assets, clipId)) return 0;
        const ecs::EntityId who = world::characterOf(scene, entity);
        const u32 id = nextLayerId();
        bool any = false;
        eachCharacterMesh(scene, who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            const SkeletonAsset* skel = assets.skeleton(s.skeleton.id);
            if (!skel) return;
            AnimLayer l{};
            l.clip              = clipId;
            l.slot              = AnimLayer::Layer;
            l.id                = id;
            l.rate              = (std::max)(o.rate, 0.0f);
            l.targetWeight      = std::clamp(o.weight, 0.0f, 1.0f);
            l.fadeIn            = (std::max)(o.fadeIn, 1e-3f);
            l.fadeOut           = (std::max)(o.fadeOut, 1e-3f);
            l.stays             = true;
            l.blendMode         = static_cast<u8>(o.blendMode);
            l.referenceClip     = o.referenceClip;
            l.referenceTime     = o.referenceTime;
            l.referenceFromRest = o.referenceFromRest;
            l.maskName          = std::string(o.mask);
            l.bone              = (!o.mask.empty() && !findBoneMask(o.mask)) ? skel->findBone(o.mask) : -1;
            // Insert before Action/OneShot so stage 2 (Layers) always precedes stage 3 (OneShot/Action).
            const auto at = std::find_if(s.layers.begin(), s.layers.end(), [](const AnimLayer& x) {
                return x.slot == AnimLayer::Action || x.slot == AnimLayer::OneShot;
            });
            s.layers.insert(at, std::move(l));
            any = true;
        });
        return any ? id : 0;
    }

    void removeAnimLayer(Scene& scene, ecs::EntityId entity, u32 layerId, f32 fadeOut)
    {
        const ecs::EntityId who = world::characterOf(scene, entity);
        eachCharacterMesh(scene, who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            for (AnimLayer& l : s.layers)
                if (l.id == layerId) { l.leaving = true; l.fadeOut = (std::max)(fadeOut, 1e-3f); }
        });
    }

    void setAnimLayerWeight(Scene& scene, ecs::EntityId entity, u32 layerId, f32 weight)
    {
        const ecs::EntityId who = world::characterOf(scene, entity);
        const f32 w = std::clamp(weight, 0.0f, 1.0f);
        eachCharacterMesh(scene, who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            for (AnimLayer& l : s.layers) if (l.id == layerId) l.targetWeight = w;
        });
    }

    f32 getAnimCurveValue(const Scene& scene, ecs::EntityId entity, std::string_view name, f32 fallback)
    {
        f32 result = fallback;
        bool found = false;
        const u32 h = morphHash(name);
        const ecs::EntityId who = world::characterOf(scene, entity);
        eachCharacterMesh(const_cast<Scene&>(scene), who, [&](ecs::EntityId, SkinnedMeshComponent& s) {
            if (found) return;
            for (const auto& [k, v] : s.curves) if (k == h) { result = v; found = true; return; }
        });
        return result;
    }

    // =================================================================================
    // Pre-pose and post-pose hooks
    // =================================================================================
    PoseHookHandle registerPoseHook(PoseHookPoint point, i32 priority, PoseHookFn fn, ecs::EntityId entity)
    {
        if (!fn) return {};
        std::lock_guard lock(g_hookMutex);
        const u32 id = g_nextHookId++;
        g_poseHooks.push_back({ id, point, priority, entity, std::move(fn) });
        std::stable_sort(g_poseHooks.begin(), g_poseHooks.end(),
                         [](const RegisteredPoseHook& a, const RegisteredPoseHook& b) { return a.priority < b.priority; });
        return { id };
    }

    void unregisterPoseHook(PoseHookHandle handle)
    {
        if (!handle.id) return;
        std::lock_guard lock(g_hookMutex);
        std::erase_if(g_poseHooks, [&](const RegisteredPoseHook& h) { return h.id == handle.id; });
    }

    void clearPoseHooks()
    {
        std::lock_guard lock(g_hookMutex);
        g_poseHooks.clear();
    }

    void snapshotPoseHooks(std::vector<RegisteredPoseHook>& preHooks, std::vector<RegisteredPoseHook>& postHooks)
    {
        preHooks.clear();
        postHooks.clear();
        std::lock_guard lock(g_hookMutex);
        for (const RegisteredPoseHook& h : g_poseHooks)
        {
            if (h.point == PoseHookPoint::BeforePose) preHooks.push_back(h);
            else postHooks.push_back(h);
        }
    }

    // =================================================================================
    // Hero upper-body wave clip (.achanim)
    // =================================================================================
    AnimClipAsset makeHeroWaveClip(const SkeletonAsset& skel)
    {
        AnimClipAsset clip{};
        clip.name      = "Hero Upper Wave";
        clip.duration  = 1.2f;
        clip.frameRate = 30.0f;
        clip.looping   = true;
        clip.rootMotion = false;

        // Upper-body bones on the 63-bone creature skeleton:
        // Right arm points along (+0.76, -0.65, 0) in rest pose; +Z rotation raises it high overhead.
        const auto addBoneTrack = [&](const char* boneName, auto rotAtPhase) {
            const i32 bi = skel.findBone(boneName);
            if (bi < 0) return;
            BoneTrack tr{};
            tr.boneIndex = bi;
            tr.boneName  = boneName;
            constexpr u32 kFrames = 37;
            tr.rotations.reserve(kFrames);
            for (u32 k = 0; k < kFrames; ++k)
            {
                const f32 ph = static_cast<f32>(k) / static_cast<f32>(kFrames - 1);
                tr.rotations.push_back({ ph * clip.duration, rotAtPhase(ph).normalized() });
            }
            clip.tracks.push_back(std::move(tr));
        };

        // Subtle friendly upper-body lean & head tilt while waving
        addBoneTrack("Spine2", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi);
            return Quat::fromAxisAngle({ 0, 0, 1 }, -4.0f * kDegToRad) * Quat::fromAxisAngle({ 0, 1, 0 }, (10.0f + s * 4.0f) * kDegToRad);
        });
        addBoneTrack("Chest", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi);
            return Quat::fromAxisAngle({ 0, 0, 1 }, -5.0f * kDegToRad) * Quat::fromAxisAngle({ 0, 1, 0 }, (12.0f + s * 5.0f) * kDegToRad);
        });
        addBoneTrack("Neck", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi);
            return Quat::fromAxisAngle({ 0, 0, 1 }, (-6.0f + s * 3.0f) * kDegToRad);
        });
        addBoneTrack("Head", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi);
            return Quat::fromAxisAngle({ 0, 0, 1 }, (-8.0f + s * 4.0f) * kDegToRad) * Quat::fromAxisAngle({ 1, 0, 0 }, -6.0f * kDegToRad);
        });

        // Right arm raised high and waving side-to-side clearly above head level
        addBoneTrack("ClavicleR", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi * 2.0f);
            return Quat::fromAxisAngle({ 0, 0, 1 }, (24.0f + s * 4.0f) * kDegToRad);
        });
        addBoneTrack("UpperArmR", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi * 2.0f);
            return Quat::fromAxisAngle({ 0, 0, 1 }, (82.0f + s * 10.0f) * kDegToRad) *
                   Quat::fromAxisAngle({ 1, 0, 0 }, -22.0f * kDegToRad) *
                   Quat::fromAxisAngle({ 0, 1, 0 }, -14.0f * kDegToRad);
        });
        addBoneTrack("ForearmR", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi * 2.0f);
            return Quat::fromAxisAngle({ 0, 0, 1 }, (54.0f + s * 32.0f) * kDegToRad) *
                   Quat::fromAxisAngle({ 0, 1, 0 }, -16.0f * kDegToRad);
        });
        addBoneTrack("HandR", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi * 2.0f - 0.35f);
            return Quat::fromAxisAngle({ 0, 0, 1 }, (s * 22.0f) * kDegToRad);
        });

        // Left arm relaxed in a natural running counter-position
        addBoneTrack("UpperArmL", [](f32 ph) {
            const f32 s = std::sin(ph * kTwoPi);
            return Quat::fromAxisAngle({ 0, 0, 1 }, 26.0f * kDegToRad) * Quat::fromAxisAngle({ 1, 0, 0 }, (18.0f + s * 14.0f) * kDegToRad);
        });
        addBoneTrack("ForearmL", [](f32) {
            return Quat::fromAxisAngle({ 1, 0, 0 }, -48.0f * kDegToRad);
        });

        // Named float curve & animation events
        FloatCurve waveCurve{};
        waveCurve.name = "waveIntensity";
        waveCurve.hash = morphHash(waveCurve.name);
        waveCurve.keys = { { 0.0f, 0.5f }, { 0.3f, 1.0f }, { 0.6f, 0.5f }, { 0.9f, 1.0f }, { 1.2f, 0.5f } };
        clip.curves.push_back(std::move(waveCurve));

        clip.events = {
            { 0.30f, "wave_peak", 1.0f },
            { 0.90f, "wave_peak", -1.0f }
        };

        (void)compressAnimClip(clip, &skel, 0.002f);
        return clip;
    }

    u64 ensureHeroWaveClip(AssetDatabase& assets)
    {
        const u64 id = AssetDatabase::idFromPath(kHeroWaveClipPath);
        if (assets.animClip(id)) return id;

        // Try loading existing .achanim file from Content/Animations/
        if (const u64 loaded = loadAnimClipFile(assets, kHeroWaveClipPath)) return loaded;

        // Otherwise build, compress, save to project content path, and register
        const SkeletonAsset skel = world::makeCreatureSkeleton();
        AnimClipAsset clip = makeHeroWaveClip(skel);
        const std::string diskPath = assets.contentRoot() + kHeroWaveClipPath;
        if (saveAnimClipFile(diskPath, clip))
        {
            ACH_LOG_INFO("Anim", "Saved compressed hero wave clip '{}' ({} -> {} B, max err {:.3f} mm)",
                         diskPath, clip.compressed.uncompressedBytes, serializeAnimClip(clip).size(), clip.compressed.maxErrorMeters * 1000.0f);
        }
        return assets.addAnimClip(kHeroWaveClipPath, std::move(clip));
    }

    // =================================================================================
    // Telemetry
    // =================================================================================
    AnimSystemStats lastAnimSystemStats() noexcept
    {
        std::lock_guard lock(g_statsMutex);
        return g_lastAnimStats;
    }

    void setLastAnimSystemStats(const AnimSystemStats& stats) noexcept
    {
        std::lock_guard lock(g_statsMutex);
        g_lastAnimStats = stats;
    }

    // =================================================================================
    // Self-test & 100-character CPU benchmark (T22.1)
    // =================================================================================
    std::string checkAnimRuntime(AssetDatabase& assets)
    {
        const auto nearf = [](f32 a, f32 b, f32 eps = 1e-3f) { return std::abs(a - b) <= eps; };
        const SkeletonAsset skel = world::makeCreatureSkeleton();
        const u64 skelId = assets.skeleton(AssetDatabase::idFromPath(world::kCreatureSkeleton))
            ? AssetDatabase::idFromPath(world::kCreatureSkeleton)
            : assets.addSkeleton(world::kCreatureSkeleton, skel);
        const SkeletonAsset& s = *assets.skeleton(skelId);

        // 1. Round-trip of .achanim file + error-bounded compression below tolerance
        {
            AnimClipAsset raw = makeHeroWaveClip(s);
            raw.compressed = {}; // test fresh compression from raw tracks
            raw.rootMotion = true;
            raw.rootBone   = "Hips";
            // Add a moving Hips track too so both pos and rot compression are exercised
            {
                BoneTrack hips{};
                hips.boneIndex = s.findBone("Hips");
                hips.boneName  = "Hips";
                for (u32 i = 0; i <= 36; ++i)
                {
                    const f32 ph = static_cast<f32>(i) / 36.0f;
                    const f32 t = ph * raw.duration;
                    Vec3 p = s.bones[static_cast<usize>(hips.boneIndex)].restPosition;
                    p.y += std::sin(ph * kTwoPi * 2.0f) * 0.04f;
                    p.z += ph * 1.8f;
                    hips.positions.push_back({ t, p });
                    hips.rotations.push_back({ t, Quat::fromAxisAngle({ 0, 1, 0 }, ph * 0.25f) });
                }
                raw.tracks.push_back(std::move(hips));
            }

            constexpr f32 kTol = 0.002f; // 2 mm at bone-chain endpoints
            const ClipCompressionReport rep = compressAnimClip(raw, &s, kTol);
            ACH_LOG_INFO("Anim", "T22.1 compression: {} B -> {} B ({:.2f}x), keys {} -> {}, max end-effector error {:.4f} mm (tol {:.1f} mm)",
                         rep.uncompressedBytes, rep.compressedBytes, rep.ratio, rep.keysBefore, rep.keysAfter, rep.maxErrorMeters * 1000.0f, kTol * 1000.0f);
            if (rep.maxErrorMeters > kTol)
                return std::format("compression error {:.5f} m exceeds tolerance {:.5f} m", rep.maxErrorMeters, kTol);
            if (rep.compressedBytes >= rep.uncompressedBytes)
                return std::format("compressed clip ({} B) not smaller than uncompressed ({} B)", rep.compressedBytes, rep.uncompressedBytes);

            // Round-trip via binary bytes (same format saved to .achanim)
            const std::vector<u8> bytes = serializeAnimClip(raw);
            AnimClipAsset loaded{};
            if (!deserializeAnimClip(bytes.data(), bytes.size(), loaded))
                return "failed to deserialize .achanim";
            if (loaded.name != raw.name || !nearf(loaded.duration, raw.duration, 1e-5f) ||
                !nearf(loaded.frameRate, raw.frameRate, 1e-5f) || loaded.looping != raw.looping ||
                loaded.rootMotion != raw.rootMotion || loaded.rootBone != raw.rootBone ||
                loaded.events.size() != raw.events.size() || loaded.curves.size() != raw.curves.size() ||
                !loaded.compressed.valid)
                return ".achanim header/metadata mismatch after round-trip";

            // Compare sampled pose & float curve before and after round-trip
            Pose pa, pb;
            sampleClipFast(s, raw, 0.43f, pa);
            sampleClipFast(s, loaded, 0.43f, pb);
            for (usize b = 0; b < s.bones.size(); ++b)
            {
                if ((pa.positions[b] - pb.positions[b]).length() > 1e-5f) return ".achanim round-trip position mismatch";
                if (quatAngleRad(pa.rotations[b], pb.rotations[b]) > 1e-5f) return ".achanim round-trip rotation mismatch";
            }
            const f32 cRaw = findCurveValue(pa.curves, "waveIntensity", -1.0f);
            const f32 cLoad = findCurveValue(pb.curves, "waveIntensity", -1.0f);
            if (cRaw < 0.0f || !nearf(cRaw, cLoad, 1e-5f)) return ".achanim round-trip float curve mismatch";

            // Also verify disk save + load round-trip in temp path
            const std::string tmpFile = assets.contentRoot() + "Tools/logs/selftest_roundtrip.achanim";
            if (!saveAnimClipFile(tmpFile, raw)) return "failed to save .achanim to disk";
            AnimClipAsset fromDisk{};
            const bool diskOk = loadAnimClipFromDisk(tmpFile, fromDisk);
            std::error_code ec;
            std::filesystem::remove(tmpFile, ec);
            if (!diskOk || fromDisk.events.size() != raw.events.size() || fromDisk.curves.size() != raw.curves.size())
                return "disk .achanim round-trip failed";

            // Also measure compression on a full 63-bone combat clip (Creature Swing Left)
            const u64 swingId = AssetDatabase::idFromPath(world::kSwingLeftClip);
            if (world::loadFighterAsset(assets, swingId))
            {
                if (const AnimClipAsset* swing = assets.animClip(swingId))
                {
                    AnimClipAsset swingCopy = *swing;
                    const ClipCompressionReport sRep = compressAnimClip(swingCopy, &s, kTol);
                    ACH_LOG_INFO("Anim", "T22.1 63-bone clip compression ('{}'): {} B -> {} B ({:.2f}x), keys {} -> {}, max err {:.4f} mm (tol {:.1f} mm)",
                                 swingCopy.name, sRep.uncompressedBytes, sRep.compressedBytes, sRep.ratio,
                                 sRep.keysBefore, sRep.keysAfter, sRep.maxErrorMeters * 1000.0f, kTol * 1000.0f);
                    if (sRep.maxErrorMeters > kTol)
                        return std::format("63-bone clip compression error {:.5f} m > {:.5f} m", sRep.maxErrorMeters, kTol);
                }
            }
        }

        // 2. Root motion over 10 loops equals 10 times one loop (across loop points & through blend)
        {
            AnimClipAsset rmClip{};
            rmClip.name       = "SelfTestRootWalk";
            rmClip.duration   = 0.8f;
            rmClip.frameRate  = 30.0f;
            rmClip.looping    = true;
            rmClip.rootMotion = true;
            rmClip.rootBone   = "Hips";
            const i32 hipsIdx = s.findBone("Hips");
            BoneTrack tr{};
            tr.boneIndex = hipsIdx;
            tr.boneName  = "Hips";
            constexpr f32 kLoopDistZ = 2.4f;
            for (u32 i = 0; i <= 24; ++i)
            {
                const f32 ph = static_cast<f32>(i) / 24.0f;
                const Vec3 rest = s.bones[static_cast<usize>(hipsIdx)].restPosition;
                tr.positions.push_back({ ph * rmClip.duration, rest + Vec3{ 0.0f, std::sin(ph * kTwoPi) * 0.04f, ph * kLoopDistZ } });
                tr.rotations.push_back({ ph * rmClip.duration, Quat::identity() });
            }
            rmClip.tracks.push_back(std::move(tr));

            AnimSampleCursor cursor{};
            const RootMotionDelta oneLoop = extractRootMotion(s, rmClip, 0.0f, rmClip.duration, &cursor);
            if (!oneLoop.valid || !nearf(oneLoop.translation.z, kLoopDistZ, 1e-4f))
                return std::format("single-loop root motion {:.4f} != {:.4f}", oneLoop.translation.z, kLoopDistZ);

            // Step 10 loops with non-dividing dt (1/53 s) so every loop wraps mid-frame
            const f32 totalT = rmClip.duration * 10.0f;
            const f32 dt = 1.0f / 53.0f;
            f32 t = 0.0f;
            Vec3 accum{};
            while (t < totalT)
            {
                const f32 next = (std::min)(t + dt, totalT);
                const RootMotionDelta stepRm = extractRootMotion(s, rmClip, t, next, &cursor);
                accum += stepRm.translation;
                t = next;
            }
            if (!nearf(accum.z, oneLoop.translation.z * 10.0f, 1e-3f) || std::abs(accum.x) > 1e-4f)
                return std::format("10-loop root motion ({:.4f}) != 10x single loop ({:.4f})", accum.z, oneLoop.translation.z * 10.0f);

            // Verify pose has root XZ stripped (stays at rest XZ while bobbing in Y)
            Pose p;
            sampleClipFast(s, rmClip, 0.4f, p, &cursor);
            stripRootMotionFromPose(s, rmClip, p, &cursor);
            const Vec3 restHips = s.bones[static_cast<usize>(hipsIdx)].restPosition;
            if (std::abs(p.positions[static_cast<usize>(hipsIdx)].z - restHips.z) > 1e-4f)
                return "root motion XZ was not stripped from pose";

            // Verify root motion through a 1D blend (50% between 2.4 m/loop and 4.8 m/loop -> 3.6 m/loop)
            AnimClipAsset rmFast = rmClip;
            rmFast.name = "SelfTestRootRun";
            for (auto& k : rmFast.tracks[0].positions)
                k.value.z = s.bones[static_cast<usize>(hipsIdx)].restPosition.z + (k.time / rmFast.duration) * (kLoopDistZ * 2.0f);
            const u64 idSlow = assets.addAnimClip("selftest://rm_slow", rmClip);
            const u64 idFast = assets.addAnimClip("selftest://rm_fast", rmFast);
            BlendSpace1D bs{};
            bs.samples = { { 0.0f, idSlow }, { 1.0f, idFast } };
            Pose bsPose;
            RootMotionDelta bsRm{};
            // Sample 10 loops through BlendSpace1D at alpha = 0.5
            Vec3 blendAccum{};
            const u32 steps = 80;
            for (u32 i = 0; i < steps; ++i)
            {
                const f32 p0 = static_cast<f32>(i) / static_cast<f32>(steps);
                const f32 p1 = static_cast<f32>(i + 1) / static_cast<f32>(steps);
                bs.evaluate(s, assets, 0.5f, p1, bsPose, p0, &bsRm);
                blendAccum += bsRm.translation;
            }
            if (!nearf(blendAccum.z, kLoopDistZ * 1.5f, 2e-2f))
                return std::format("blended root motion {:.4f} != {:.4f}", blendAccum.z, kLoopDistZ * 1.5f);

            // Verify root motion moves a CharacterControllerComponent entity through SimPhysics::step over 10 loops
            {
                Scene ccScene;
                const ecs::EntityId e = ccScene.createEntity("RmHero");
                auto& cc = ccScene.registry().emplace<CharacterControllerComponent>(e);
                cc.enablePlayerInput = false;
                auto& sk = ccScene.registry().emplace<SkinnedMeshComponent>(e);
                sk.skeleton.id  = skelId;
                sk.clip.id      = idSlow;
                sk.useAnimGraph = false;
                physics::SimPhysics phys;
                constexpr i32 kSteps = 480; // 480 * (1/60) = 8.0 s = exactly 10 loops of 0.8 s
                for (i32 i = 0; i < kSteps; ++i)
                {
                    updateSceneAnimations(ccScene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
                    phys.step(ccScene, 1.0f / 60.0f);
                }
                const f32 movedZ = static_cast<f32>(ccScene.transform(e).position.z);
                if (!nearf(movedZ, kLoopDistZ * 10.0f, 0.05f))
                    return std::format("CharacterController root motion over 10 loops ({:.3f} m) != {:.3f} m", movedZ, kLoopDistZ * 10.0f);
            }
        }

        // 3. Additive of a clip on itself at weight 0 changes nothing; at weight 1 applies exact delta
        {
            const AnimClipAsset wave = makeHeroWaveClip(s);
            Pose base, add, ref;
            sampleClipFast(s, wave, 0.35f, base);
            sampleClipFast(s, wave, 0.35f, add);
            sampleClipFast(s, wave, 0.0f, ref);
            const Pose original = base;
            std::vector<f32> mask;
            resolveMaskWeights(s, "UpperBody", -1, mask);

            applyAdditivePose(base, add, ref, mask, 0.0f);
            for (usize b = 0; b < s.bones.size(); ++b)
            {
                if ((base.positions[b] - original.positions[b]).length() > 1e-6f ||
                    quatAngleRad(base.rotations[b], original.rotations[b]) > 1e-6f)
                    return "additive clip at weight 0 modified the pose";
            }

            // At weight 1 with base == ref, additive must reproduce `add` on masked bones and leave unmasked untouched
            Pose test = ref;
            applyAdditivePose(test, add, ref, mask, 1.0f);
            const i32 upperArmR = s.findBone("UpperArmR");
            const i32 thighR    = s.findBone("ThighR");
            if (quatAngleRad(test.rotations[static_cast<usize>(upperArmR)], add.rotations[static_cast<usize>(upperArmR)]) > 1e-4f)
                return "additive clip at weight 1 did not match target on masked bone";
            if (quatAngleRad(test.rotations[static_cast<usize>(thighR)], ref.rotations[static_cast<usize>(thighR)]) > 1e-6f)
                return "additive clip modified unmasked bone";
        }

        // 4. Inertial blending: zero jump in position AND velocity across transition, and decays smoothly to target
        {
            const f32 dt = 1.0f / 60.0f;
            auto makePoseAt = [&](f32 t, f32 baseOffset, f32 velPos, f32 baseAng, f32 velAng) {
                Pose p;
                p.setRestPose(s);
                p.positions[0].x += baseOffset + velPos * t;
                p.rotations[1] = Quat::fromAxisAngle({ 0, 1, 0 }, baseAng + velAng * t);
                return p;
            };
            // State A moving at +1.5 m/s in X and +2.0 rad/s around Y; transitions at t = 0.5 to State B starting far away & moving opposite
            const Pose aPrev = makePoseAt(0.5f - dt, 0.0f, 1.5f, 0.0f, 2.0f);
            const Pose aNow  = makePoseAt(0.5f,      0.0f, 1.5f, 0.0f, 2.0f);
            const Pose bNow  = makePoseAt(0.0f,     -0.6f, -1.2f, -0.8f, -1.5f);
            const Pose bNext = makePoseAt(dt,       -0.6f, -1.2f, -0.8f, -1.5f);

            InertialBlendState ib{};
            ib.start(aNow, aPrev, dt, bNow, bNext, dt, 0.30f);

            // At t = 0+: exact position match with aNow
            Pose out0 = bNow;
            ib.apply(0.0f, out0);
            if ((out0.positions[0] - aNow.positions[0]).length() > 1e-5f ||
                quatAngleRad(out0.rotations[1], aNow.rotations[1]) > 1e-5f)
                return "inertial blend jumped in position at transition";

            // At t = eps (tiny step): exact velocity match with State A (zero jump in speed)
            const f32 eps = 1e-4f;
            InertialBlendState ibVel = ib;
            Pose bEps = makePoseAt(eps, -0.6f, -1.2f, -0.8f, -1.5f);
            ibVel.apply(eps, bEps);
            const f32 posVelBefore = (aNow.positions[0].x - aPrev.positions[0].x) / dt;
            const f32 posVelAfter  = (bEps.positions[0].x - out0.positions[0].x) / eps;
            const f32 angVelBefore = quatToRotVec(aNow.rotations[1] * aPrev.rotations[1].conjugate()).y / dt;
            const f32 angVelAfter  = quatToRotVec(bEps.rotations[1] * out0.rotations[1].conjugate()).y / eps;
            if (std::abs(posVelAfter - posVelBefore) > 0.05f)
                return std::format("inertial blend jumped in linear velocity ({:.3f} -> {:.3f})", posVelBefore, posVelAfter);
            if (std::abs(angVelAfter - angVelBefore) > 0.05f)
                return std::format("inertial blend jumped in angular velocity ({:.3f} -> {:.3f})", angVelBefore, angVelAfter);

            // After full duration: exactly reaches State B
            Pose bEnd = makePoseAt(0.35f, -0.6f, -1.2f, -0.8f, -1.5f);
            const Pose bRef = bEnd;
            ib.apply(0.35f, bEnd);
            if (ib.active || (bEnd.positions[0] - bRef.positions[0]).length() > 1e-5f ||
                quatAngleRad(bEnd.rotations[1], bRef.rotations[1]) > 1e-5f)
                return "inertial blend did not finish cleanly at target pose";
        }

        // 5. One-shot action over running graph returns cleanly to the graph + fixed hook order
        {
            const BuiltinCharacterIds bi = registerBuiltinCharacter(assets);
            AnimClipAsset shortShot = *assets.animClip(bi.waveClip);
            shortShot.name     = "SelfTestOneShot";
            shortShot.duration = 0.4f;
            shortShot.looping  = false;
            const u64 shotId = assets.addAnimClip("selftest://oneshot", std::move(shortShot));

            Scene scene;
            const ecs::EntityId e = scene.createEntity("Runner");
            auto& sk = scene.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id  = bi.skeletonId;
            sk.useAnimGraph = true;
            sk.speedParam   = 1.0f;

            // Verify PrePose and PostPose hook ordering relative to LookAt
            std::vector<i32> order;
            const auto hPre  = registerPoseHook(PoseHookPoint::BeforePose, 0, [&](PoseHookContext&) { order.push_back(1); }, e);
            const auto hPost = registerPoseHook(PoseHookPoint::AfterPose,  0, [&](PoseHookContext&) { order.push_back(2); }, e);
            updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
            unregisterPoseHook(hPre);
            unregisterPoseHook(hPost);
            if (order.size() != 2 || order[0] != 1 || order[1] != 2)
                return "pose hooks did not execute in BeforePose -> AfterPose order";

            // The same on the worker threads, for everybody (review: they looked into lists of their own, which are empty).
            {
                Scene crowd;
                for (u32 i = 0; i < 16; ++i)
                {
                    auto& one = crowd.registry().emplace<SkinnedMeshComponent>(crowd.createEntity("One"));
                    one.skeleton.id = bi.skeletonId;
                    one.speedParam  = static_cast<f32>(i) / 16.0f;
                }
                std::atomic<u32> before{ 0 }, after{ 0 };
                const auto all1 = registerPoseHook(PoseHookPoint::BeforePose, 0, [&](PoseHookContext&) { ++before; std::this_thread::sleep_for(std::chrono::microseconds(200)); });
                const auto all2 = registerPoseHook(PoseHookPoint::AfterPose, 0, [&](PoseHookContext&) { ++after; });
                JobSystem jobs;
                updateSceneAnimations(crowd, assets, 1.0f / 60.0f, true, &jobs, true, nullptr);
                unregisterPoseHook(all1);
                unregisterPoseHook(all2);
                if (before != 16 || after != 16) return std::format("pose hooks of 16 characters on several threads ran {} and {} times", before.load(), after.load());
            }

            // Trigger one-shot on UpperBody while graph runs
            const u32 playId = playOneShot(scene, assets, e, shotId, { "UpperBody", 0.05f, 0.10f, 1.0f });
            if (playId == 0 || !isOneShotPlaying(scene, e) || oneShotPart(scene, e) != "UpperBody")
                return "one-shot did not start or report mask part";

            // Advance past full duration + fadeOut -> must return cleanly to the running graph
            for (i32 f = 0; f < 40; ++f) updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
            if (isOneShotPlaying(scene, e) || !oneShotPart(scene, e).empty())
                return "one-shot did not end and return to the running graph";

            // Verify matrices now match a clean graph-only character at the same time
            Scene cleanScene;
            const ecs::EntityId ec = cleanScene.createEntity("CleanRunner");
            auto& skc = cleanScene.registry().emplace<SkinnedMeshComponent>(ec);
            skc.skeleton.id  = bi.skeletonId;
            skc.useAnimGraph = true;
            skc.speedParam   = 1.0f;
            for (i32 f = 0; f < 41; ++f) updateSceneAnimations(cleanScene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
            if (sk.skinMatrices.size() != skc.skinMatrices.size()) return "one-shot return matrix count mismatch";
            for (usize b = 0; b < sk.skinMatrices.size(); ++b)
            {
                const Vec3 d = sk.boneModelPositions[b] - skc.boneModelPositions[b];
                if (d.length() > 1e-4f) return "one-shot did not return cleanly to graph pose";
            }
        }

        // 6. Old scene gives the exact same matrices as before (single clip + T21.6 layer + look-at, inertial blend off)
        {
            const BuiltinCharacterIds bi = registerBuiltinCharacter(assets);
            const SkeletonAsset& mSkel = *assets.skeleton(bi.skeletonId);
            const AnimClipAsset& walk  = *assets.animClip(bi.walkClip);
            const bool prevInertial = inertialBlendingEnabled();
            setInertialBlendingEnabled(false);

            Scene oldScene;
            const ecs::EntityId e = oldScene.createEntity("OldMannequin");
            auto& sk = oldScene.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id   = bi.skeletonId;
            sk.clip.id       = bi.walkClip;
            sk.useAnimGraph  = false;
            sk.inertialBlend = false;
            sk.animTime      = 0.37f;
            sk.lookAtEnabled = true;
            sk.lookAtTarget  = { 0.5f, 1.6f, 2.0f };
            sk.lookAtWeight  = 0.8f;
            updateSceneAnimations(oldScene, assets, 0.0f, false, nullptr, true, nullptr);

            // Reference calculation using exact pre-T22.1 pipeline
            Pose refPose;
            sampleClip(mSkel, walk, 0.37f, refPose);
            solveLookAt(mSkel, refPose, { 0.5f, 1.6f, 2.0f }, 0.8f);
            std::vector<Mat4> refSkin;
            computeSkinPalette(mSkel, refPose, refSkin);
            setInertialBlendingEnabled(prevInertial);

            if (sk.skinMatrices.size() != refSkin.size()) return "old scene matrix count mismatch";
            for (usize b = 0; b < refSkin.size(); ++b)
            {
                const f32* ma = &sk.skinMatrices[b].m._11;
                const f32* mb = &refSkin[b].m._11;
                for (i32 k = 0; k < 16; ++k)
                    if (std::abs(ma[k] - mb[k]) > 1e-5f) return "old scene matrices differed from pre-T22.1";
            }
        }

        // 7. Performance benchmark: 100 characters <= 1.0 ms CPU
        //    Each character has a 12-bone skeleton with running locomotion BlendSpace1D state machine
        //    + an active upper-body wave layer (compressed clip) + skinning palette computation,
        //    measured single-threaded over 120 steady-state frames (after warm-up).
        {
            const BuiltinCharacterIds bi = registerBuiltinCharacter(assets);
            AnimClipAsset waveCopy = *assets.animClip(bi.waveClip);
            (void)compressAnimClip(waveCopy, assets.skeleton(bi.skeletonId), 0.002f);
            const u64 compWaveId = assets.addAnimClip("selftest://bench_wave_comp", std::move(waveCopy));

            Scene benchScene;
            for (i32 i = 0; i < 100; ++i)
            {
                const ecs::EntityId e = benchScene.createEntity("Char");
                auto& sk = benchScene.registry().emplace<SkinnedMeshComponent>(e);
                sk.skeleton.id  = bi.skeletonId;
                sk.useAnimGraph = true;
                sk.speedParam   = 0.25f + 0.75f * (static_cast<f32>(i % 10) / 9.0f);
                sk.animTime     = static_cast<f32>(i) * 0.037f;
                // Add an active upper-body layer on every character so layers + masks + compressed sampling are all in the number
                AnimLayer l{};
                l.clip         = compWaveId;
                l.slot         = AnimLayer::Layer;
                l.id           = static_cast<u32>(i + 1);
                l.weight       = 1.0f;
                l.targetWeight = 0.85f;
                l.stays        = true;
                l.maskName     = "UpperBody";
                sk.layers.push_back(std::move(l));
            }
            // Warm-up (binds cursors, allocates persistent runtime buffers once)
            for (i32 w = 0; w < 5; ++w)
                updateSceneAnimations(benchScene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);

            constexpr i32 kBenchFrames = 120;
            const auto t0 = std::chrono::steady_clock::now();
            for (i32 f = 0; f < kBenchFrames; ++f)
                updateSceneAnimations(benchScene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
            const auto t1 = std::chrono::steady_clock::now();
            const f64 avgMs = std::chrono::duration<f64, std::milli>(t1 - t0).count() / static_cast<f64>(kBenchFrames);
            ACH_LOG_INFO("Anim", "T22.1 100-character CPU bench (1 thread, 12-bone BlendSpace1D + UpperBody masked compressed layer + skin palette): {:.3f} ms/frame (budget <= 1.000 ms)", avgMs);
            if (avgMs > 1.0)
                return std::format("100 characters took {:.3f} ms CPU (> 1.0 ms budget)", avgMs);

            // Also benchmark 100 x 63-bone characters (compressed single clip + UpperBody masked wave layer + skin palette)
            const u64 wave63Id = ensureHeroWaveClip(assets);
            const u64 swingId = AssetDatabase::idFromPath(world::kSwingLeftClip);
            u64 base63Id = wave63Id;
            if (world::loadFighterAsset(assets, swingId))
            {
                if (const AnimClipAsset* swing = assets.animClip(swingId))
                {
                    AnimClipAsset compSwing = *swing;
                    compSwing.looping = true;
                    (void)compressAnimClip(compSwing, &s, 0.002f);
                    base63Id = assets.addAnimClip("selftest://bench_63_comp", std::move(compSwing));
                }
            }
            Scene bench63;
            for (i32 i = 0; i < 100; ++i)
            {
                const ecs::EntityId e = bench63.createEntity("HeroChar");
                auto& sk = bench63.registry().emplace<SkinnedMeshComponent>(e);
                sk.skeleton.id  = skelId;
                sk.clip.id      = base63Id;
                sk.useAnimGraph = false;
                sk.animTime     = static_cast<f32>(i) * 0.023f;
                AnimLayer l{};
                l.clip         = wave63Id;
                l.slot         = AnimLayer::Layer;
                l.id           = static_cast<u32>(i + 1);
                l.weight       = 1.0f;
                l.targetWeight = 0.85f;
                l.stays        = true;
                l.maskName     = "UpperBody";
                sk.layers.push_back(std::move(l));
            }
            JobSystem benchJobs;
            for (i32 w = 0; w < 5; ++w)
                updateSceneAnimations(bench63, assets, 1.0f / 60.0f, true, &benchJobs, true, nullptr);
            const auto t2 = std::chrono::steady_clock::now();
            for (i32 f = 0; f < kBenchFrames; ++f)
                updateSceneAnimations(bench63, assets, 1.0f / 60.0f, true, &benchJobs, true, nullptr);
            const auto t3 = std::chrono::steady_clock::now();
            const f64 avg63MtMs = std::chrono::duration<f64, std::milli>(t3 - t2).count() / static_cast<f64>(kBenchFrames);
            ACH_LOG_INFO("Anim", "T22.1 100-character 63-bone CPU bench (JobSystem MT, compressed clip + UpperBody masked layer + 63-bone skin palette): {:.3f} ms/frame", avg63MtMs);
        }

        return {};
    }
}

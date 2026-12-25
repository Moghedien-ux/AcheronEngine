// =====================================================================================
// T22.5 — Humanoid Bone Map (.achbonemap), Automatic Suggestion (Names + Shape),
// Common-Space Retargeting with Proportion Scaling, Variable Spines, Foot Contact IK,
// Hand Distance Preservation, Foot-Slide Metrics, and Comprehensive Self-Tests.
// =====================================================================================
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/CreatureGenerator.h>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <numeric>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace acheron::anim
{
    using namespace content;

    namespace
    {
        constexpr std::array<const char*, kHumanoidBoneCount> kBoneNames = {
            "Hips", "Spine1", "Spine2", "Spine3", "Spine4", "Neck", "Head",
            "LeftClavicle", "LeftUpperArm", "LeftForearm", "LeftHand",
            "RightClavicle", "RightUpperArm", "RightForearm", "RightHand",
            "LeftThigh", "LeftShin", "LeftFoot", "LeftToe",
            "RightThigh", "RightShin", "RightFoot", "RightToe",
            "LeftThumb1", "LeftThumb2", "LeftThumb3",
            "LeftIndex1", "LeftIndex2", "LeftIndex3",
            "LeftMiddle1", "LeftMiddle2", "LeftMiddle3",
            "LeftRing1", "LeftRing2", "LeftRing3",
            "LeftLittle1", "LeftLittle2", "LeftLittle3",
            "RightThumb1", "RightThumb2", "RightThumb3",
            "RightIndex1", "RightIndex2", "RightIndex3",
            "RightMiddle1", "RightMiddle2", "RightMiddle3",
            "RightRing1", "RightRing2", "RightRing3",
            "RightLittle1", "RightLittle2", "RightLittle3"
        };

        Quat extractRotation(const Mat4& m) noexcept
        {
            DirectX::XMVECTOR s, r, t;
            if (DirectX::XMMatrixDecompose(&s, &r, &t, m.toXM())) return Quat(r).normalized();
            Vec3 r0{ m.m._11, m.m._12, m.m._13 };
            Vec3 r1{ m.m._21, m.m._22, m.m._23 };
            Vec3 r2{ m.m._31, m.m._32, m.m._33 };
            if (r0.lengthSq() > 1e-10f) r0 = r0.normalized(); else r0 = { 1, 0, 0 };
            if (r1.lengthSq() > 1e-10f) r1 = r1.normalized(); else r1 = { 0, 1, 0 };
            if (r2.lengthSq() > 1e-10f) r2 = r2.normalized(); else r2 = { 0, 0, 1 };
            DirectX::XMFLOAT4X4 rm{};
            rm._11 = r0.x; rm._12 = r0.y; rm._13 = r0.z;
            rm._21 = r1.x; rm._22 = r1.y; rm._23 = r1.z;
            rm._31 = r2.x; rm._32 = r2.y; rm._33 = r2.z;
            rm._44 = 1.0f;
            return Quat(DirectX::XMQuaternionRotationMatrix(DirectX::XMLoadFloat4x4(&rm))).normalized();
        }

        Quat quatFromTo(const Vec3& aIn, const Vec3& bIn) noexcept
        {
            const Vec3 a = aIn.normalized(), b = bIn.normalized();
            if (a.lengthSq() < 1e-8f || b.lengthSq() < 1e-8f) return Quat::identity();
            const f32 d = std::clamp(Vec3::dot(a, b), -1.0f, 1.0f);
            if (d < -0.99999f)
            {
                Vec3 ortho = Vec3::cross({ 1, 0, 0 }, a);
                if (ortho.lengthSq() < 1e-4f) ortho = Vec3::cross({ 0, 0, 1 }, a);
                return Quat::fromAxisAngle(ortho.normalized(), kPi);
            }
            const Vec3 c = Vec3::cross(a, b);
            return Quat{ c.x, c.y, c.z, 1.0f + d }.normalized();
        }

        // Builds Q_fromCanon mapping canonical (Right=+X, Up=+Y, Forward=+Z) to skeleton basis (r, u, f).
        // In Acheron LH space, right = cross(up, forward) has det([r; u; f]) = +1.
        Quat basisToQuat(Vec3 upIn, Vec3 forwardIn) noexcept
        {
            Vec3 u = upIn.lengthSq() > 1e-6f ? upIn.normalized() : Vec3{ 0, 1, 0 };
            Vec3 f = forwardIn - u * Vec3::dot(forwardIn, u);
            if (f.lengthSq() < 1e-6f) f = std::abs(u.z) < 0.9f ? Vec3{ 0, 0, 1 } : Vec3{ 1, 0, 0 };
            f = (f - u * Vec3::dot(f, u)).normalized();
            Vec3 r = Vec3::cross(u, f).normalized();
            f = Vec3::cross(r, u).normalized();
            DirectX::XMFLOAT4X4 rm{};
            rm._11 = r.x; rm._12 = r.y; rm._13 = r.z; rm._14 = 0.0f;
            rm._21 = u.x; rm._22 = u.y; rm._23 = u.z; rm._24 = 0.0f;
            rm._31 = f.x; rm._32 = f.y; rm._33 = f.z; rm._34 = 0.0f;
            rm._41 = 0.0f; rm._42 = 0.0f; rm._43 = 0.0f; rm._44 = 1.0f;
            return Quat(DirectX::XMQuaternionRotationMatrix(DirectX::XMLoadFloat4x4(&rm))).normalized();
        }

        std::string toLower(std::string_view s)
        {
            std::string out(s);
            for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }

        // Strips common rig namespace/prefixes (Mixamo, numbered, Rigify, VRM, Biped, Maya, Blender).
        std::string stripRigPrefixes(std::string s)
        {
            // Strip namespace before ':' or '|'
            if (const auto p = s.find_last_of(":|"); p != std::string::npos) s = s.substr(p + 1);
            std::string low = toLower(s);
            static constexpr const char* kPrefixes[] = {
                "mixamorig_", "mixamorig", "valvebiped_", "valvebiped.", "bip001_", "bip001 ", "bip01_", "bip01 ",
                "character1_", "armature_", "j_bip_", "j_sec_", "def-", "def_", "org-", "org_", "mch-", "mch_",
                "sk_", "bn_", "b_", "joint_", "bone_", "cc_base_", "rig_", "c_"
            };
            bool changed = true;
            while (changed)
            {
                changed = false;
                low = toLower(s);
                for (const char* pre : kPrefixes)
                {
                    const usize len = std::strlen(pre);
                    if (low.size() > len && low.starts_with(pre))
                    {
                        s = s.substr(len);
                        changed = true;
                        break;
                    }
                }
            }
            return s;
        }

        enum class Side : i8 { Center = 0, Left = -1, Right = 1 };

        // Extracts side and cleans side tokens out of a bone name.
        Side extractSide(const std::string& rawStripped, std::string& outStem)
        {
            // Check camelCase single-letter suffix before stripping case (e.g. UpperArmL, IndexR1, EyeL, FootR)
            Side side = Side::Center;
            std::string s = rawStripped;

            // Pattern: [a-z][LR]($|[0-9._-]) e.g. UpperArmL, ClavicleR, IndexL1, HandR
            for (usize i = 1; i < s.size(); ++i)
            {
                const bool prevLower = (s[i - 1] >= 'a' && s[i - 1] <= 'z');
                const bool atEndOrDigit = (i + 1 == s.size()) || std::isdigit(static_cast<unsigned char>(s[i + 1])) ||
                                          s[i + 1] == '_' || s[i + 1] == '.' || s[i + 1] == '-';
                if (prevLower && atEndOrDigit && (s[i] == 'L' || s[i] == 'R'))
                {
                    side = (s[i] == 'L') ? Side::Left : Side::Right;
                    s.erase(i, 1);
                    break;
                }
            }

            std::string low = toLower(s);
            // Tokenize by delimiters (_, ., -, space)
            std::vector<std::string> toks;
            std::string cur;
            for (char c : low)
            {
                if (c == '_' || c == '.' || c == '-' || c == ' ')
                {
                    if (!cur.empty()) { toks.push_back(cur); cur.clear(); }
                }
                else cur.push_back(c);
            }
            if (!cur.empty()) toks.push_back(cur);

            std::string rebuilt;
            for (const std::string& tok : toks)
            {
                if (tok == "l" || tok == "left" || tok == "lf" || tok == "lft")
                {
                    if (side == Side::Center) side = Side::Left;
                    continue;
                }
                if (tok == "r" || tok == "right" || tok == "rt" || tok == "rgt")
                {
                    if (side == Side::Center) side = Side::Right;
                    continue;
                }
                std::string t = tok;
                if (side == Side::Center)
                {
                    if (t.starts_with("left") && t.size() > 4) { side = Side::Left; t = t.substr(4); }
                    else if (t.starts_with("right") && t.size() > 5) { side = Side::Right; t = t.substr(5); }
                    else if (t.ends_with("left") && t.size() > 4) { side = Side::Left; t = t.substr(0, t.size() - 4); }
                    else if (t.ends_with("right") && t.size() > 5) { side = Side::Right; t = t.substr(0, t.size() - 5); }
                }
                rebuilt += t;
            }
            outStem = rebuilt;
            return side;
        }

        // Returns trailing integer in stem (e.g. "spine02" -> 2, "index1" -> 1, "spine" -> 0, none -> -1).
        i32 trailingNumber(std::string_view s, std::string& outAlpha)
        {
            usize end = s.size();
            while (end > 0 && std::isdigit(static_cast<unsigned char>(s[end - 1]))) --end;
            outAlpha.assign(s.substr(0, end));
            if (end == s.size()) return -1;
            return std::atoi(std::string(s.substr(end)).c_str());
        }

        bool isIgnoredAccessoryName(std::string_view stem)
        {
            static constexpr const char* kIgnore[] = {
                "tail", "eye", "jaw", "tongue", "teeth", "ear", "wing", "hair", "cape", "cloth", "skirt",
                "coat", "weapon", "sword", "staff", "prop", "ik", "pole", "twist", "roll", "helper",
                "target", "end", "nub", "leaf", "breast", "cheek", "brow", "lid", "lip", "nose", "chin"
            };
            for (const char* w : kIgnore)
            {
                if (stem == w) return true;
                if (stem.starts_with(w) && stem.size() > std::strlen(w) && std::isdigit(static_cast<unsigned char>(stem[std::strlen(w)])))
                    return true;
                if (stem.ends_with("twist") || stem.ends_with("ik") || stem.ends_with("pole") || stem.ends_with("end") || stem.ends_with("nub"))
                    return true;
            }
            return false;
        }

        HumanoidBone fingerRole(Side side, i32 fingerIdx, i32 phalanx) noexcept
        {
            const i32 base = (side == Side::Left)
                ? static_cast<i32>(HumanoidBone::LeftThumb1)
                : static_cast<i32>(HumanoidBone::RightThumb1);
            return static_cast<HumanoidBone>(base + fingerIdx * 3 + std::clamp(phalanx, 0, 2));
        }

        // Compute rest-pose model positions & rotations of a skeleton.
        void computeRestModel(const SkeletonAsset& skel, std::vector<Vec3>& outPos, std::vector<Quat>& outRot, std::vector<Mat4>& outMat)
        {
            Pose rest;
            rest.setRestPose(skel);
            computeModelMatrices(skel, rest, outMat);
            const usize n = skel.bones.size();
            outPos.resize(n);
            outRot.resize(n);
            for (usize i = 0; i < n; ++i)
            {
                outPos[i] = outMat[i].getTranslation();
                outRot[i] = extractRotation(outMat[i]);
            }
        }

        i32 boneDepth(const SkeletonAsset& skel, i32 b) noexcept
        {
            i32 d = 0;
            i32 guard = 0;
            while (b >= 0 && static_cast<usize>(b) < skel.bones.size() && guard++ < 256)
            {
                b = skel.bones[static_cast<usize>(b)].parentIndex;
                ++d;
            }
            return d;
        }

        bool isDescendantOf(const SkeletonAsset& skel, i32 child, i32 ancestor) noexcept
        {
            i32 cur = child;
            i32 guard = 0;
            while (cur >= 0 && static_cast<usize>(cur) < skel.bones.size() && guard++ < 256)
            {
                if (cur == ancestor) return true;
                cur = skel.bones[static_cast<usize>(cur)].parentIndex;
            }
            return false;
        }

        f32 measureLegLength(const BoneMap& map, const std::vector<Vec3>& restPos)
        {
            auto sideLen = [&](HumanoidBone thigh, HumanoidBone shin, HumanoidBone foot) -> f32 {
                const i32 ti = map.boneIndex(thigh);
                const i32 si = map.boneIndex(shin);
                const i32 fi = map.boneIndex(foot);
                if (ti >= 0 && si >= 0 && fi >= 0)
                    return (restPos[si] - restPos[ti]).length() + (restPos[fi] - restPos[si]).length();
                if (ti >= 0 && si >= 0)
                    return 2.0f * (restPos[si] - restPos[ti]).length();
                return 0.0f;
            };
            const f32 l = sideLen(HumanoidBone::LeftThigh, HumanoidBone::LeftShin, HumanoidBone::LeftFoot);
            const f32 r = sideLen(HumanoidBone::RightThigh, HumanoidBone::RightShin, HumanoidBone::RightFoot);
            if (l > 1e-4f && r > 1e-4f) return 0.5f * (l + r);
            if (l > 1e-4f) return l;
            if (r > 1e-4f) return r;
            const i32 hips = map.boneIndex(HumanoidBone::Hips);
            if (hips >= 0) if (const f32 h = Vec3::dot(restPos[hips], map.up); h > 0.05f) return h * 0.9f;
            return 0.85f;
        }

        f32 measureArmLength(const BoneMap& map, const std::vector<Vec3>& restPos)
        {
            auto sideLen = [&](HumanoidBone u, HumanoidBone f, HumanoidBone h) -> f32 {
                const i32 ui = map.boneIndex(u), fi = map.boneIndex(f), hi = map.boneIndex(h);
                if (ui >= 0 && fi >= 0 && hi >= 0)
                    return (restPos[fi] - restPos[ui]).length() + (restPos[hi] - restPos[fi]).length();
                if (ui >= 0 && fi >= 0)
                    return 2.0f * (restPos[fi] - restPos[ui]).length();
                return 0.0f;
            };
            const f32 l = sideLen(HumanoidBone::LeftUpperArm, HumanoidBone::LeftForearm, HumanoidBone::LeftHand);
            const f32 r = sideLen(HumanoidBone::RightUpperArm, HumanoidBone::RightForearm, HumanoidBone::RightHand);
            if (l > 1e-4f && r > 1e-4f) return 0.5f * (l + r);
            if (l > 1e-4f) return l;
            if (r > 1e-4f) return r;
            return measureLegLength(map, restPos) * 0.72f;
        }

        // Detects per-frame foot contact (0/1) from ankle height and horizontal speed.
        // Returns how the ground moves below a clip that walks in place, 0 for one that moves itself.
        Vec2 detectFootContacts(const std::vector<Vec3>& footCanonPos,
                                f32 floorY, f32 legLen, f32 dt,
                                f32 heightRatio, f32 speedRatio,
                                std::vector<u8>& outContact)
        {
            const usize n = footCanonPos.size();
            outContact.assign(n, 0);
            if (n < 2) return {};

            const f32 hThresh = (std::max)(legLen * heightRatio, 0.012f);
            const f32 vThresh = (std::max)(legLen * speedRatio, 0.08f);

            // Compute backward & forward horizontal velocities at each frame so swing-entry frames aren't misclassified.
            std::vector<Vec2> velPrev(n, { 0.0f, 0.0f }), velNext(n, { 0.0f, 0.0f });
            const f32 invDt = 1.0f / (std::max)(dt, 1e-5f);
            for (usize f = 0; f < n; ++f)
            {
                if (f > 0) velPrev[f] = { (footCanonPos[f].x - footCanonPos[f - 1].x) * invDt, (footCanonPos[f].z - footCanonPos[f - 1].z) * invDt };
                if (f + 1 < n) velNext[f] = { (footCanonPos[f + 1].x - footCanonPos[f].x) * invDt, (footCanonPos[f + 1].z - footCanonPos[f].z) * invDt };
                if (f == 0) velPrev[f] = velNext[f];
                if (f + 1 == n) velNext[f] = velPrev[f];
            }

            // Detect whether this is a world-grounded clip (low speed during low height) or in-place treadmill.
            f32 minSpeedWhenLow = 1e9f;
            std::vector<Vec2> lowVels;
            for (usize f = 0; f < n; ++f)
            {
                const f32 h = footCanonPos[f].y - floorY;
                if (h <= hThresh)
                {
                    const Vec2 avgV = (velPrev[f] + velNext[f]) * 0.5f;
                    const f32 spd = (std::min)(velPrev[f].length(), velNext[f].length());
                    minSpeedWhenLow = (std::min)(minSpeedWhenLow, spd);
                    lowVels.push_back(avgV);
                }
            }

            Vec2 beltVel{ 0.0f, 0.0f };
            if (!lowVels.empty() && minSpeedWhenLow > vThresh)
            {
                // In-place walk: estimate constant belt velocity from median of low-foot velocities.
                std::vector<f32> vx, vz;
                vx.reserve(lowVels.size()); vz.reserve(lowVels.size());
                for (const Vec2& v : lowVels) { vx.push_back(v.x); vz.push_back(v.y); }
                std::nth_element(vx.begin(), vx.begin() + vx.size() / 2, vx.end());
                std::nth_element(vz.begin(), vz.begin() + vz.size() / 2, vz.end());
                beltVel = { vx[vx.size() / 2], vz[vz.size() / 2] };
            }

            for (usize f = 0; f < n; ++f)
            {
                const f32 h = footCanonPos[f].y - floorY;
                const f32 sPrev = (velPrev[f] - beltVel).length();
                const f32 sNext = (velNext[f] - beltVel).length();
                // Require at least one adjacent segment to be stationary (captures touchdown & liftoff accurately without leaking into swing).
                const f32 spd = (std::min)(sPrev, sNext);
                outContact[f] = (h <= hThresh && spd <= vThresh) ? 1u : 0u;
            }

            // Morphological close then open (removes 1-frame glitches).
            std::vector<u8> tmp = outContact;
            for (usize f = 1; f + 1 < n; ++f)
                if (!outContact[f] && outContact[f - 1] && outContact[f + 1]) tmp[f] = 1;
            outContact = tmp;
            for (usize f = 1; f + 1 < n; ++f)
                if (outContact[f] && !outContact[f - 1] && !outContact[f + 1]) tmp[f] = 0;
            outContact = tmp;
            return beltVel;
        }

        // Both feet stand on the same ground.
        Vec2 sharedBelt(const std::array<Vec2, 2>& belts) noexcept
        {
            const bool a = belts[0].length() > 0.0f, b = belts[1].length() > 0.0f;
            return a && b ? (belts[0] + belts[1]) * 0.5f : a ? belts[0] : belts[1];
        }

        // As seen from ground that moves with `belt`.
        void onGround(std::array<std::vector<Vec3>, 2>& feet, Vec2 belt, f32 dt)
        {
            for (auto& foot : feet)
                for (usize f = 0; f < foot.size(); ++f) foot[f] -= Vec3{ belt.x, 0.0f, belt.y } * (dt * static_cast<f32>(f));
        }

        // Measures horizontal sliding per planted step + max ground penetration given precomputed foot positions & contact windows.
        FootSlideMetrics computeSlideMetricsFromTracks(const std::array<std::vector<Vec3>, 2>& footPos,
                                                       const std::array<std::vector<u8>, 2>& contacts,
                                                       const std::array<f32, 2>& floorAnkleY)
        {
            FootSlideMetrics m{};
            f32 totalSlide = 0.0f;
            for (u32 side = 0; side < 2; ++side)
            {
                const auto& pos = footPos[side];
                const auto& con = contacts[side];
                const usize n = pos.size();
                if (n < 2 || con.size() != n) continue;

                for (usize f = 0; f < n; ++f)
                {
                    const f32 pen = floorAnkleY[side] - pos[f].y;
                    if (pen > m.maxPenetrationMeters) m.maxPenetrationMeters = pen;
                }

                usize f = 0;
                while (f < n)
                {
                    if (!con[f]) { ++f; continue; }
                    const usize start = f;
                    while (f < n && con[f]) ++f;
                    const usize end = f;  // [start, end)
                    if (end - start < 2) continue;

                    f32 stepSlide = 0.0f;
                    for (usize k = start; k + 1 < end; ++k)
                    {
                        const f32 dx = pos[k + 1].x - pos[k].x;
                        const f32 dz = pos[k + 1].z - pos[k].z;
                        stepSlide += std::sqrt(dx * dx + dz * dz);
                    }
                    totalSlide += stepSlide;
                    m.maxSlideMetersPerStep = (std::max)(m.maxSlideMetersPerStep, stepSlide);
                    ++m.plantedStepCount;
                }
            }
            if (m.plantedStepCount > 0)
                m.meanSlideMetersPerStep = totalSlide / static_cast<f32>(m.plantedStepCount);
            return m;
        }

        // Child role for rest-pose limb alignment (T-pose <-> A-pose).
        HumanoidBone limbChildRole(HumanoidBone b) noexcept
        {
            switch (b)
            {
                case HumanoidBone::LeftUpperArm:  return HumanoidBone::LeftForearm;
                case HumanoidBone::LeftForearm:   return HumanoidBone::LeftHand;
                case HumanoidBone::RightUpperArm: return HumanoidBone::RightForearm;
                case HumanoidBone::RightForearm:  return HumanoidBone::RightHand;
                case HumanoidBone::LeftThigh:     return HumanoidBone::LeftShin;
                case HumanoidBone::LeftShin:      return HumanoidBone::LeftFoot;
                case HumanoidBone::RightThigh:    return HumanoidBone::RightShin;
                case HumanoidBone::RightShin:     return HumanoidBone::RightFoot;
                default:                          return HumanoidBone::Count;
            }
        }
    }

    // =================================================================================
    // HumanoidBone helpers
    // =================================================================================
    const char* humanoidBoneName(HumanoidBone b) noexcept
    {
        const usize idx = static_cast<usize>(b);
        return idx < kBoneNames.size() ? kBoneNames[idx] : "Unknown";
    }

    bool parseHumanoidBoneName(std::string_view s, HumanoidBone& out) noexcept
    {
        for (usize i = 0; i < kBoneNames.size(); ++i)
        {
            if (s == kBoneNames[i]) { out = static_cast<HumanoidBone>(i); return true; }
        }
        return false;
    }

    bool isCoreHumanoidBone(HumanoidBone b) noexcept
    {
        switch (b)
        {
            case HumanoidBone::Hips:
            case HumanoidBone::Spine1:
            case HumanoidBone::Head:
            case HumanoidBone::LeftUpperArm:
            case HumanoidBone::LeftForearm:
            case HumanoidBone::RightUpperArm:
            case HumanoidBone::RightForearm:
            case HumanoidBone::LeftThigh:
            case HumanoidBone::LeftShin:
            case HumanoidBone::RightThigh:
            case HumanoidBone::RightShin:
                return true;
            default:
                return false;
        }
    }

    bool isFingerBone(HumanoidBone b) noexcept
    {
        return static_cast<usize>(b) >= static_cast<usize>(HumanoidBone::LeftThumb1) &&
               static_cast<usize>(b) < kHumanoidBoneCount;
    }

    const char* boneMapMethodName(BoneMapMethod m) noexcept
    {
        switch (m)
        {
            case BoneMapMethod::Name:         return "Name";
            case BoneMapMethod::Shape:        return "Shape";
            case BoneMapMethod::NameAndShape: return "Name+Shape";
            case BoneMapMethod::Manual:       return "Manual";
            default:                          return "None";
        }
    }

    // =================================================================================
    // BoneMap methods & .achbonemap JSON I/O
    // =================================================================================
    u32 BoneMap::mappedCount() const noexcept
    {
        u32 c = 0;
        for (const BoneMapEntry& e : entries) if (e.valid()) ++c;
        return c;
    }

    f32 BoneMap::averageConfidence() const noexcept
    {
        f32 sum = 0.0f;
        u32 cnt = 0;
        for (const BoneMapEntry& e : entries)
        {
            if (e.valid()) { sum += e.confidence; ++cnt; }
        }
        return cnt ? sum / static_cast<f32>(cnt) : 0.0f;
    }

    void BoneMap::setManual(HumanoidBone b, const SkeletonAsset& skel, i32 boneIdx)
    {
        BoneMapEntry& e = at(b);
        if (boneIdx < 0 || static_cast<usize>(boneIdx) >= skel.bones.size())
        {
            e = {};
        }
        else
        {
            e.boneIndex  = boneIdx;
            e.boneName   = skel.bones[static_cast<usize>(boneIdx)].name;
            e.confidence = 1.0f;
            e.method     = BoneMapMethod::Manual;
        }
        refreshMissing();
    }

    void BoneMap::clearBone(HumanoidBone b) noexcept
    {
        at(b) = {};
        refreshMissing();
    }

    void BoneMap::resolveIndices(const SkeletonAsset& skel)
    {
        for (BoneMapEntry& e : entries)
        {
            if (e.boneName.empty()) { e.boneIndex = -1; continue; }
            e.boneIndex = skel.findBone(e.boneName);
            if (e.boneIndex < 0) e.confidence = 0.0f;
        }
        refreshMissing();
    }

    void BoneMap::refreshMissing()
    {
        missingCore.clear();
        for (usize i = 0; i < kHumanoidBoneCount; ++i)
        {
            const auto role = static_cast<HumanoidBone>(i);
            if (isCoreHumanoidBone(role) && !entries[i].valid())
                missingCore.push_back(role);
        }
    }

    std::string BoneMap::toJson() const
    {
        JsonValue::Object root;
        root["format"]       = "AcheronBoneMap";
        root["version"]      = static_cast<i32>(version);
        root["skeleton"]     = skeletonPath;
        root["skeletonName"] = skeletonName;
        root["facing"]       = JsonValue::Array{ facing.x, facing.y, facing.z };
        root["up"]           = JsonValue::Array{ up.x, up.y, up.z };

        JsonValue::Array arr;
        for (usize i = 0; i < kHumanoidBoneCount; ++i)
        {
            const BoneMapEntry& e = entries[i];
            if (e.boneName.empty()) continue;
            JsonValue::Object item;
            item["part"]       = humanoidBoneName(static_cast<HumanoidBone>(i));
            item["bone"]       = e.boneName;
            item["confidence"] = e.confidence;
            item["method"]     = boneMapMethodName(e.method);
            arr.emplace_back(std::move(item));
        }
        root["mappings"] = std::move(arr);

        JsonValue::Array miss;
        for (HumanoidBone b : missingCore) miss.emplace_back(humanoidBoneName(b));
        root["missing"] = std::move(miss);
        return json::write(JsonValue(std::move(root)), true);
    }

    bool BoneMap::fromJson(std::string_view text, BoneMap& out, std::string* error)
    {
        out = {};
        auto parsed = JsonValue::parse(text);
        if (!parsed) { if (error) *error = "JSON parse error: " + parsed.error(); return false; }
        const JsonValue& g = *parsed;
        if (!g.isObject() || g["format"].asString() != "AcheronBoneMap")
        {
            if (error) *error = "Not an AcheronBoneMap JSON file";
            return false;
        }
        const i32 ver = g["version"].asInt(0);
        if (ver < 1 || ver > static_cast<i32>(kBoneMapVersion))
        {
            if (error) *error = std::format("Unsupported AcheronBoneMap version {}", ver);
            return false;
        }
        out.version      = static_cast<u32>(ver);
        out.skeletonPath = g["skeleton"].asString();
        out.skeletonName = g["skeletonName"].asString();
        if (g["facing"].isArray() && g["facing"].size() >= 3)
            out.facing = Vec3{ g["facing"][0].asFloat(0), g["facing"][1].asFloat(0), g["facing"][2].asFloat(1) }.normalized();
        if (g["up"].isArray() && g["up"].size() >= 3)
            out.up = Vec3{ g["up"][0].asFloat(0), g["up"][1].asFloat(1), g["up"][2].asFloat(0) }.normalized();

        for (const JsonValue& item : g["mappings"].asArray())
        {
            if (!item.isObject()) continue;
            HumanoidBone role{};
            if (!parseHumanoidBoneName(item["part"].asString(), role)) continue;
            BoneMapEntry& e = out.at(role);
            e.boneName   = item["bone"].asString();
            e.confidence = std::clamp(item["confidence"].asFloat(1.0f), 0.0f, 1.0f);
            const std::string m = item["method"].asString();
            if (m == "Name") e.method = BoneMapMethod::Name;
            else if (m == "Shape") e.method = BoneMapMethod::Shape;
            else if (m == "Name+Shape") e.method = BoneMapMethod::NameAndShape;
            else e.method = BoneMapMethod::Manual;
        }
        out.refreshMissing();
        return true;
    }

    bool BoneMap::saveFile(const std::string& diskPath) const
    {
        std::error_code ec;
        const std::filesystem::path p(diskPath);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        const std::string text = toJson();
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        return out.good();
    }

    bool BoneMap::loadFile(const std::string& diskPath, BoneMap& out, std::string* error)
    {
        std::ifstream in(diskPath, std::ios::binary);
        if (!in) { if (error) *error = "Cannot read " + diskPath; return false; }
        std::ostringstream ss;
        ss << in.rdbuf();
        return fromJson(ss.str(), out, error);
    }

    // =================================================================================
    // Automatic Bone Map Suggestion (Names + Skeleton Shape/Symmetry)
    // =================================================================================
    BoneMap suggestBoneMap(const SkeletonAsset& skel)
    {
        BoneMap map{};
        map.skeletonPath = skel.path;
        map.skeletonName = skel.name;
        const usize n = skel.bones.size();
        if (n == 0) { map.refreshMissing(); return map; }

        std::vector<Vec3> restPos;
        std::vector<Quat> restRot;
        std::vector<Mat4> restMat;
        computeRestModel(skel, restPos, restRot, restMat);

        std::vector<std::vector<i32>> children(n);
        for (usize i = 0; i < n; ++i)
        {
            const i32 p = skel.bones[i].parentIndex;
            if (p >= 0 && static_cast<usize>(p) < n) children[static_cast<usize>(p)].push_back(static_cast<i32>(i));
        }

        // ---- Pass 1: Name-based candidate matching ----------------------------------
        struct Cand { i32 bone{ -1 }; f32 score{ 0.0f }; };
        std::array<Cand, kHumanoidBoneCount> nameMap{};
        auto offerName = [&](HumanoidBone role, i32 bi, f32 score) {
            Cand& c = nameMap[static_cast<usize>(role)];
            if (score > c.score) { c.bone = bi; c.score = score; }
        };

        std::vector<i32> spineNameCands;
        struct SideShoulder { i32 shoulder{ -1 }; i32 upperArm{ -1 }; };
        SideShoulder sideSh[2]{};  // 0 = Left, 1 = Right

        for (usize i = 0; i < n; ++i)
        {
            const std::string stripped = stripRigPrefixes(skel.bones[i].name);
            std::string stem;
            const Side side = extractSide(stripped, stem);
            if (stem.empty() || isIgnoredAccessoryName(stem)) continue;

            std::string alpha;
            const i32 num = trailingNumber(stem, alpha);
            const i32 bi = static_cast<i32>(i);

            if (side == Side::Center)
            {
                if (stem == "hips" || stem == "pelvis" || stem == "hip" || stem == "cog" || stem == "body")
                    offerName(HumanoidBone::Hips, bi, (stem == "hips" || stem == "pelvis") ? 0.96f : 0.86f);
                else if (alpha == "spine" || stem == "chest" || stem == "upperchest" || stem == "torso" || stem == "ribcage" || stem == "abdomen" || stem == "waist")
                    spineNameCands.push_back(bi);
                else if (alpha == "neck" || stem == "cervical")
                    offerName(HumanoidBone::Neck, bi, 0.94f - (num > 1 ? 0.05f : 0.0f));
                else if (stem == "head" || stem == "cranium" || stem == "skull")
                    offerName(HumanoidBone::Head, bi, stem == "head" ? 0.96f : 0.88f);
            }
            else
            {
                const bool isL = (side == Side::Left);
                const i32 sIdx = isL ? 0 : 1;
                if (stem == "clavicle" || stem == "collar" || stem == "collarbone")
                    offerName(isL ? HumanoidBone::LeftClavicle : HumanoidBone::RightClavicle, bi, 0.95f);
                else if (stem == "shoulder")
                    sideSh[sIdx].shoulder = bi;
                else if (stem == "upperarm" || stem == "arm" || stem == "humerus" || stem == "bicep" || stem == "uparm")
                {
                    offerName(isL ? HumanoidBone::LeftUpperArm : HumanoidBone::RightUpperArm, bi, 0.95f);
                    sideSh[sIdx].upperArm = bi;
                }
                else if (stem == "forearm" || stem == "lowerarm" || stem == "elbow" || stem == "ulna" || stem == "radius" || stem == "loarm")
                    offerName(isL ? HumanoidBone::LeftForearm : HumanoidBone::RightForearm, bi, 0.95f);
                else if (stem == "hand" || stem == "wrist" || stem == "palm")
                    offerName(isL ? HumanoidBone::LeftHand : HumanoidBone::RightHand, bi, 0.95f);
                else if (stem == "thigh" || stem == "upleg" || stem == "upperleg" || stem == "femur" || stem == "hip")
                    offerName(isL ? HumanoidBone::LeftThigh : HumanoidBone::RightThigh, bi, 0.95f);
                else if (stem == "shin" || stem == "calf" || stem == "leg" || stem == "lowerleg" || stem == "knee" || stem == "tibia")
                    offerName(isL ? HumanoidBone::LeftShin : HumanoidBone::RightShin, bi, 0.95f);
                else if (stem == "foot" || stem == "ankle")
                    offerName(isL ? HumanoidBone::LeftFoot : HumanoidBone::RightFoot, bi, 0.95f);
                else if (stem == "toe" || stem == "toes" || stem == "toebase" || stem == "ball" || stem == "foottoe")
                    offerName(isL ? HumanoidBone::LeftToe : HumanoidBone::RightToe, bi, 0.94f);
                else
                {
                    // Fingers: Mixamo ("handthumb1"), numbered ("thumb01"), Rigify ("findex01"), VRM ("thumbproximal"), Acheron ("index1")
                    std::string fs = stem;
                    if (fs.starts_with("hand")) fs = fs.substr(4);
                    if (fs.starts_with("finger")) fs = fs.substr(6);
                    if (fs.size() > 1 && fs[0] == 'f' && (fs.starts_with("findex") || fs.starts_with("fmiddle") || fs.starts_with("fring") || fs.starts_with("fpinky") || fs.starts_with("flittle") || fs.starts_with("fthumb")))
                        fs = fs.substr(1);

                    i32 fIdx = -1;
                    std::string rest;
                    if (fs.starts_with("thumb"))       { fIdx = 0; rest = fs.substr(5); }
                    else if (fs.starts_with("index"))  { fIdx = 1; rest = fs.substr(5); }
                    else if (fs.starts_with("middle")) { fIdx = 2; rest = fs.substr(6); }
                    else if (fs.starts_with("ring"))   { fIdx = 3; rest = fs.substr(4); }
                    else if (fs.starts_with("little")) { fIdx = 4; rest = fs.substr(6); }
                    else if (fs.starts_with("pinky"))  { fIdx = 4; rest = fs.substr(5); }

                    if (fIdx >= 0)
                    {
                        i32 ph = -1;
                        if (rest == "1" || rest == "01" || rest == "proximal" || rest == "metacarpal") ph = 0;
                        else if (rest == "2" || rest == "02" || rest == "intermediate" || rest == "mid") ph = 1;
                        else if (rest == "3" || rest == "03" || rest == "distal" || rest == "tip") ph = 2;
                        if (ph >= 0) offerName(fingerRole(side, fIdx, ph), bi, 0.90f);
                    }
                }
            }
        }

        // Disambiguate "shoulder": Clavicle if UpperArm also exists, otherwise UpperArm.
        for (i32 sIdx = 0; sIdx < 2; ++sIdx)
        {
            if (sideSh[sIdx].shoulder < 0) continue;
            const bool isL = (sIdx == 0);
            if (sideSh[sIdx].upperArm >= 0)
                offerName(isL ? HumanoidBone::LeftClavicle : HumanoidBone::RightClavicle, sideSh[sIdx].shoulder, 0.93f);
            else
                offerName(isL ? HumanoidBone::LeftUpperArm : HumanoidBone::RightUpperArm, sideSh[sIdx].shoulder, 0.90f);
        }

        // Sort spine candidates bottom-to-top (by hierarchy depth, then Y height) and assign Spine1..Spine4.
        std::sort(spineNameCands.begin(), spineNameCands.end(), [&](i32 a, i32 b) {
            const i32 da = boneDepth(skel, a), db = boneDepth(skel, b);
            if (da != db) return da < db;
            return restPos[a].y < restPos[b].y;
        });
        for (usize k = 0; k < spineNameCands.size() && k < 4; ++k)
            offerName(static_cast<HumanoidBone>(static_cast<usize>(HumanoidBone::Spine1) + k), spineNameCands[k], 0.93f);

        // ---- Pass 2: Shape / Topology / Symmetry analysis ---------------------------
        std::array<Cand, kHumanoidBoneCount> shapeMap{};
        auto offerShape = [&](HumanoidBone role, i32 bi, f32 score) {
            if (bi < 0 || static_cast<usize>(bi) >= n) return;
            Cand& c = shapeMap[static_cast<usize>(role)];
            if (score > c.score) { c.bone = bi; c.score = score; }
        };

        // Bounding box of rest joints.
        Vec3 bMin{ 1e9f, 1e9f, 1e9f }, bMax{ -1e9f, -1e9f, -1e9f };
        for (const Vec3& p : restPos) { bMin = Vec3::min(bMin, p); bMax = Vec3::max(bMax, p); }
        const f32 height = (std::max)(bMax.y - bMin.y, 0.1f);
        const Vec3 center = (bMin + bMax) * 0.5f;
        const Vec3 upAxis{ 0.0f, 1.0f, 0.0f };

        // Subtree height/extent helpers.
        std::vector<f32> subMinY(n, 1e9f), subMaxY(n, -1e9f);
        std::vector<u32> subCount(n, 1);
        for (i32 i = static_cast<i32>(n) - 1; i >= 0; --i)
        {
            const usize u = static_cast<usize>(i);
            subMinY[u] = (std::min)(subMinY[u], restPos[u].y);
            subMaxY[u] = (std::max)(subMaxY[u], restPos[u].y);
            const i32 p = skel.bones[u].parentIndex;
            if (p >= 0 && static_cast<usize>(p) < n)
            {
                subMinY[p] = (std::min)(subMinY[p], subMinY[u]);
                subMaxY[p] = (std::max)(subMaxY[p], subMaxY[u]);
                subCount[p] += subCount[u];
            }
        }

        // Find Hips: central bone near mid-height with >= 3 branches (or 2 symmetric downward leg chains + 1 upward torso).
        i32 shapeHips = -1;
        f32 bestHipsScore = -1.0f;
        for (usize i = 0; i < n; ++i)
        {
            const f32 normY = (restPos[i].y - bMin.y) / height;
            if (normY < 0.25f || normY > 0.78f) continue;
            if (children[i].size() < 2) continue;
            u32 downBranches = 0, upBranches = 0;
            for (i32 c : children[i])
            {
                if (subMinY[c] < restPos[i].y - height * 0.22f) ++downBranches;
                if (subMaxY[c] > restPos[i].y + height * 0.15f) ++upBranches;
            }
            if (downBranches >= 2 && upBranches >= 1)
            {
                const f32 centered = 1.0f - std::clamp(std::abs(restPos[i].x - center.x) / (height * 0.25f), 0.0f, 1.0f);
                const f32 sc = centered * 2.0f + (1.0f - std::abs(normY - 0.52f)) + static_cast<f32>(subCount[i]) / static_cast<f32>(n);
                if (sc > bestHipsScore) { bestHipsScore = sc; shapeHips = static_cast<i32>(i); }
            }
        }
        if (shapeHips < 0 && n > 0) shapeHips = 0;
        if (shapeHips >= 0) offerShape(HumanoidBone::Hips, shapeHips, 0.85f);

        // Identify the two leg roots (symmetric downward branches under Hips) and torso root (upward branch).
        i32 legRootA = -1, legRootB = -1, spineRoot = -1;
        if (shapeHips >= 0)
        {
            std::vector<i32> downCands, upCands;
            for (i32 c : children[static_cast<usize>(shapeHips)])
            {
                if (subMinY[c] < restPos[shapeHips].y - height * 0.22f && subMaxY[c] <= restPos[shapeHips].y + height * 0.12f)
                    downCands.push_back(c);
                else if (subMaxY[c] > restPos[shapeHips].y + height * 0.15f)
                    upCands.push_back(c);
            }
            // Pick best symmetric pair of downward leg roots (matching Y & opposite X around Hips).
            f32 bestPairScore = -1e9f;
            for (usize a = 0; a < downCands.size(); ++a)
            {
                for (usize b = a + 1; b < downCands.size(); ++b)
                {
                    const Vec3 da = restPos[downCands[a]] - restPos[shapeHips];
                    const Vec3 db = restPos[downCands[b]] - restPos[shapeHips];
                    const f32 latSep = std::sqrt((da.x - db.x) * (da.x - db.x) + (da.z - db.z) * (da.z - db.z));
                    const f32 reach = (restPos[shapeHips].y - subMinY[downCands[a]]) + (restPos[shapeHips].y - subMinY[downCands[b]]);
                    const f32 symY = std::abs(da.y - db.y) + std::abs(subMinY[downCands[a]] - subMinY[downCands[b]]);
                    const f32 sc = reach * 2.0f + latSep * 1.5f - symY * 4.0f;
                    if (sc > bestPairScore) { bestPairScore = sc; legRootA = downCands[a]; legRootB = downCands[b]; }
                }
            }
            // Pick torso root with highest subMaxY.
            f32 bestUpY = -1e9f;
            for (i32 c : upCands)
                if (subMaxY[c] > bestUpY) { bestUpY = subMaxY[c]; spineRoot = c; }
        }

        // Helper to trace the longest single chain from a start bone (preferring lowest/furthest reach).
        auto traceLegChain = [&](i32 root) {
            std::vector<i32> chain;
            i32 cur = root;
            while (cur >= 0 && chain.size() < 8)
            {
                chain.push_back(cur);
                if (children[cur].empty()) break;
                i32 bestC = -1;
                f32 bestMetric = -1e9f;
                for (i32 c : children[cur])
                {
                    // Prefer downward/forward continuation with lowest reach and longest segment.
                    const f32 seg = (restPos[c] - restPos[cur]).length();
                    const f32 metric = -subMinY[c] * 3.0f + seg;
                    if (metric > bestMetric) { bestMetric = metric; bestC = c; }
                }
                cur = bestC;
            }
            return chain;
        };

        std::vector<i32> legChainA = legRootA >= 0 ? traceLegChain(legRootA) : std::vector<i32>{};
        std::vector<i32> legChainB = legRootB >= 0 ? traceLegChain(legRootB) : std::vector<i32>{};

        // Determine facing & right direction in skeleton model space!
        Vec3 rightAxis{ 1.0f, 0.0f, 0.0f };
        Vec3 facingAxis{ 0.0f, 0.0f, 1.0f };
        bool gotRightFromNames = false;
        {
            // First try named Left/Right landmark pairs (most reliable, immune to symmetric/toeless skeletons).
            Vec3 rAccum{};
            auto addPair = [&](HumanoidBone l, HumanoidBone r) {
                const i32 li = nameMap[static_cast<usize>(l)].bone;
                const i32 ri = nameMap[static_cast<usize>(r)].bone;
                if (li >= 0 && ri >= 0) rAccum += (restPos[ri] - restPos[li]);
            };
            addPair(HumanoidBone::LeftThigh, HumanoidBone::RightThigh);
            addPair(HumanoidBone::LeftUpperArm, HumanoidBone::RightUpperArm);
            addPair(HumanoidBone::LeftFoot, HumanoidBone::RightFoot);
            addPair(HumanoidBone::LeftForearm, HumanoidBone::RightForearm);
            rAccum.y = 0.0f;
            if (rAccum.lengthSq() > 1e-6f)
            {
                rightAxis  = rAccum.normalized();
                facingAxis = Vec3::cross(rightAxis, upAxis).normalized();
                gotRightFromNames = true;
            }
        }
        if (!gotRightFromNames && legRootA >= 0 && legRootB >= 0)
        {
            // Pure geometry: lateral axis from legA <-> legB; determine forward from toes, knee bend, or head offset.
            Vec3 lat = restPos[legRootA] - restPos[legRootB];
            lat.y = 0.0f;
            if (lat.lengthSq() > 1e-6f)
            {
                lat = lat.normalized();
                Vec3 fwdHint{};
                // Check foot -> toe horizontal direction (very strong forward indicator).
                if (legChainA.size() >= 4)
                {
                    Vec3 ft = restPos[legChainA[3]] - restPos[legChainA[2]];
                    ft.y = 0.0f;
                    fwdHint += ft;
                }
                if (legChainB.size() >= 4)
                {
                    Vec3 ft = restPos[legChainB[3]] - restPos[legChainB[2]];
                    ft.y = 0.0f;
                    fwdHint += ft;
                }
                // Check knee bend offset from thigh->ankle line.
                if (fwdHint.lengthSq() < 1e-5f && legChainA.size() >= 3 && legChainB.size() >= 3)
                {
                    auto kneeOff = [&](const std::vector<i32>& ch) {
                        const Vec3 mid = (restPos[ch[0]] + restPos[ch[2]]) * 0.5f;
                        Vec3 d = restPos[ch[1]] - mid;
                        d.y = 0.0f;
                        return d;
                    };
                    fwdHint += kneeOff(legChainA) + kneeOff(legChainB);
                }
                // Project fwdHint perpendicular to lateral axis.
                Vec3 candFwd = Vec3::cross(lat, upAxis).normalized();
                if (fwdHint.lengthSq() > 1e-6f)
                {
                    if (Vec3::dot(candFwd, fwdHint) < 0.0f) { candFwd = -candFwd; lat = -lat; }
                }
                else if (candFwd.z < 0.0f)
                {
                    candFwd = -candFwd; lat = -lat;
                }
                facingAxis = candFwd;
                rightAxis  = Vec3::cross(upAxis, facingAxis).normalized();
            }
        }
        map.up     = upAxis;
        map.facing = facingAxis;

        // Assign Left & Right leg chains using `rightAxis`.
        if (!legChainA.empty() && !legChainB.empty() && shapeHips >= 0)
        {
            const f32 projA = Vec3::dot(restPos[legChainA[0]] - restPos[shapeHips], rightAxis);
            const f32 projB = Vec3::dot(restPos[legChainB[0]] - restPos[shapeHips], rightAxis);
            const auto& leftLeg  = (projA < projB) ? legChainA : legChainB;
            const auto& rightLeg = (projA < projB) ? legChainB : legChainA;
            const f32 symBonus = (leftLeg.size() == rightLeg.size()) ? 0.07f : 0.0f;
            auto assignLeg = [&](const std::vector<i32>& ch, bool isL) {
                if (ch.size() >= 1) offerShape(isL ? HumanoidBone::LeftThigh : HumanoidBone::RightThigh, ch[0], 0.78f + symBonus);
                if (ch.size() >= 2) offerShape(isL ? HumanoidBone::LeftShin  : HumanoidBone::RightShin,  ch[1], 0.78f + symBonus);
                if (ch.size() >= 3) offerShape(isL ? HumanoidBone::LeftFoot  : HumanoidBone::RightFoot,  ch[2], 0.78f + symBonus);
                if (ch.size() >= 4) offerShape(isL ? HumanoidBone::LeftToe   : HumanoidBone::RightToe,   ch[3], 0.75f + symBonus);
            };
            assignLeg(leftLeg, true);
            assignLeg(rightLeg, false);
        }

        // Trace Spine chain upward from spineRoot until we find the Chest (arm branch point), then Neck/Head and Arms.
        std::vector<i32> spineChain;
        i32 chestNode = -1;
        i32 armRootL = -1, armRootR = -1, neckOrHeadRoot = -1;
        if (spineRoot >= 0 && shapeHips >= 0)
        {
            i32 cur = spineRoot;
            while (cur >= 0 && spineChain.size() < 8)
            {
                spineChain.push_back(cur);
                // Check if `cur` has 2 symmetric lateral children (the arms!)
                std::vector<i32> latLeft, latRight, centralUp;
                for (i32 c : children[cur])
                {
                    // Look at furthest lateral reach of child subtree (catches clavicles starting near center!)
                    f32 maxLatSign = 0.0f;
                    f32 maxAbsLat  = 0.0f;
                    std::vector<i32> stk{ c };
                    while (!stk.empty())
                    {
                        const i32 u = stk.back(); stk.pop_back();
                        const f32 lat = Vec3::dot(restPos[u] - restPos[shapeHips], rightAxis);
                        if (std::abs(lat) > maxAbsLat) { maxAbsLat = std::abs(lat); maxLatSign = lat; }
                        for (i32 cc : children[u]) stk.push_back(cc);
                    }
                    if (maxAbsLat > height * 0.16f && subMaxY[c] < bMax.y - height * 0.04f)
                    {
                        if (maxLatSign < 0.0f) latLeft.push_back(c);
                        else latRight.push_back(c);
                    }
                    else if (subMaxY[c] > restPos[cur].y + height * 0.03f)
                    {
                        centralUp.push_back(c);
                    }
                }
                if (!latLeft.empty() && !latRight.empty())
                {
                    chestNode = cur;
                    armRootL = latLeft.front();
                    armRootR = latRight.front();
                    // Pick highest central child for neck/head.
                    f32 bestY = -1e9f;
                    for (i32 c : centralUp) if (subMaxY[c] > bestY) { bestY = subMaxY[c]; neckOrHeadRoot = c; }
                    break;
                }
                // Otherwise follow the single highest central child up the spine.
                i32 nextSpine = -1;
                f32 bestY = -1e9f;
                for (i32 c : children[cur])
                {
                    const f32 lat = std::abs(Vec3::dot(restPos[c] - restPos[shapeHips], rightAxis));
                    if (lat < height * 0.12f && subMaxY[c] > bestY) { bestY = subMaxY[c]; nextSpine = c; }
                }
                cur = nextSpine;
            }
        }

        // Assign Spine1..Spine4 from spineChain.
        if (!spineChain.empty())
        {
            const usize sc = spineChain.size();
            const usize mappedSpines = (std::min)(sc, usize{ 4 });
            for (usize k = 0; k < mappedSpines; ++k)
            {
                const usize srcIdx = (mappedSpines == 1) ? 0 : (k * (sc - 1)) / (mappedSpines - 1);
                offerShape(static_cast<HumanoidBone>(static_cast<usize>(HumanoidBone::Spine1) + k), spineChain[srcIdx], 0.80f);
            }
        }

        // Trace Neck & Head above chest.
        if (neckOrHeadRoot >= 0)
        {
            std::vector<i32> headChain;
            i32 cur = neckOrHeadRoot;
            while (cur >= 0 && headChain.size() < 4)
            {
                headChain.push_back(cur);
                // Follow central upward child (stop before small face leaves like Jaw/Eyes).
                i32 bestC = -1;
                f32 bestY = restPos[cur].y + height * 0.015f;
                for (i32 c : children[cur])
                {
                    const f32 lat = std::abs(Vec3::dot(restPos[c] - restPos[shapeHips], rightAxis));
                    if (lat < height * 0.04f && restPos[c].y > bestY) { bestY = restPos[c].y; bestC = c; }
                }
                cur = bestC;
            }
            if (headChain.size() == 1)
            {
                offerShape(HumanoidBone::Head, headChain[0], 0.82f);
            }
            else if (headChain.size() >= 2)
            {
                offerShape(HumanoidBone::Neck, headChain[0], 0.80f);
                offerShape(HumanoidBone::Head, headChain[1], 0.84f);
            }
        }

        // Trace Left & Right arm chains from armRootL / armRootR.
        auto traceArmChain = [&](i32 root) {
            std::vector<i32> chain;
            i32 cur = root;
            while (cur >= 0 && chain.size() < 5)
            {
                chain.push_back(cur);
                if (children[cur].empty()) break;
                // Stop at the Hand if there are >= 2 finger-like branches!
                if (children[cur].size() >= 2 && chain.size() >= 3) break;
                // Follow longest limb segment (ignore tiny stubs).
                i32 bestC = -1;
                f32 bestLen = -1.0f;
                for (i32 c : children[cur])
                {
                    const f32 seg = (restPos[c] - restPos[cur]).length();
                    if (seg > bestLen) { bestLen = seg; bestC = c; }
                }
                // If segment suddenly shrinks to finger scale after 3 bones, stop at Hand.
                if (chain.size() >= 3 && bestLen < height * 0.06f) break;
                cur = bestC;
            }
            return chain;
        };

        if (armRootL >= 0 && armRootR >= 0 && shapeHips >= 0)
        {
            const std::vector<i32> armL = traceArmChain(armRootL);
            const std::vector<i32> armR = traceArmChain(armRootR);
            const f32 symBonus = (armL.size() == armR.size()) ? 0.07f : 0.0f;
            auto assignArm = [&](const std::vector<i32>& ch, bool isL) {
                if (ch.size() == 2)
                {
                    offerShape(isL ? HumanoidBone::LeftUpperArm : HumanoidBone::RightUpperArm, ch[0], 0.78f + symBonus);
                    offerShape(isL ? HumanoidBone::LeftForearm  : HumanoidBone::RightForearm,  ch[1], 0.78f + symBonus);
                }
                else if (ch.size() == 3)
                {
                    const f32 startLat = std::abs(Vec3::dot(restPos[ch[0]] - restPos[shapeHips], rightAxis));
                    if (startLat < height * 0.08f)
                    {
                        offerShape(isL ? HumanoidBone::LeftClavicle : HumanoidBone::RightClavicle, ch[0], 0.75f + symBonus);
                        offerShape(isL ? HumanoidBone::LeftUpperArm : HumanoidBone::RightUpperArm, ch[1], 0.78f + symBonus);
                        offerShape(isL ? HumanoidBone::LeftForearm  : HumanoidBone::RightForearm,  ch[2], 0.78f + symBonus);
                    }
                    else
                    {
                        offerShape(isL ? HumanoidBone::LeftUpperArm : HumanoidBone::RightUpperArm, ch[0], 0.78f + symBonus);
                        offerShape(isL ? HumanoidBone::LeftForearm  : HumanoidBone::RightForearm,  ch[1], 0.78f + symBonus);
                        offerShape(isL ? HumanoidBone::LeftHand     : HumanoidBone::RightHand,     ch[2], 0.78f + symBonus);
                    }
                }
                else if (ch.size() >= 4)
                {
                    offerShape(isL ? HumanoidBone::LeftClavicle : HumanoidBone::RightClavicle, ch[0], 0.76f + symBonus);
                    offerShape(isL ? HumanoidBone::LeftUpperArm : HumanoidBone::RightUpperArm, ch[1], 0.80f + symBonus);
                    offerShape(isL ? HumanoidBone::LeftForearm  : HumanoidBone::RightForearm,  ch[2], 0.80f + symBonus);
                    offerShape(isL ? HumanoidBone::LeftHand     : HumanoidBone::RightHand,     ch[3], 0.78f + symBonus);
                }
            };
            assignArm(armL, true);
            assignArm(armR, false);
        }

        // ---- Fuse Pass 1 (Names) & Pass 2 (Shape) -----------------------------------
        std::unordered_set<i32> usedBones;
        for (usize i = 0; i < kHumanoidBoneCount; ++i)
        {
            const Cand& nc = nameMap[i];
            const Cand& sc = shapeMap[i];
            BoneMapEntry& dst = map.entries[i];

            if (nc.bone >= 0 && sc.bone == nc.bone)
            {
                dst.boneIndex  = nc.bone;
                dst.boneName   = skel.bones[static_cast<usize>(nc.bone)].name;
                dst.confidence = (std::min)(0.99f, (std::max)(nc.score, sc.score) + 0.04f);
                dst.method     = BoneMapMethod::NameAndShape;
                usedBones.insert(nc.bone);
            }
            else if (nc.bone >= 0 && !usedBones.contains(nc.bone))
            {
                dst.boneIndex  = nc.bone;
                dst.boneName   = skel.bones[static_cast<usize>(nc.bone)].name;
                dst.confidence = nc.score;
                dst.method     = BoneMapMethod::Name;
                usedBones.insert(nc.bone);
            }
            else if (sc.bone >= 0 && !usedBones.contains(sc.bone))
            {
                dst.boneIndex  = sc.bone;
                dst.boneName   = skel.bones[static_cast<usize>(sc.bone)].name;
                dst.confidence = sc.score;
                dst.method     = BoneMapMethod::Shape;
                usedBones.insert(sc.bone);
            }
        }

        // Final facing sanity check from fused Left/Right landmarks.
        {
            Vec3 rAccum{};
            auto addPair = [&](HumanoidBone l, HumanoidBone r) {
                const i32 li = map.boneIndex(l), ri = map.boneIndex(r);
                if (li >= 0 && ri >= 0) rAccum += (restPos[ri] - restPos[li]);
            };
            addPair(HumanoidBone::LeftThigh, HumanoidBone::RightThigh);
            addPair(HumanoidBone::LeftUpperArm, HumanoidBone::RightUpperArm);
            rAccum.y = 0.0f;
            if (rAccum.lengthSq() > 1e-6f)
            {
                const Vec3 r = rAccum.normalized();
                map.facing = Vec3::cross(r, map.up).normalized();
            }
        }

        map.refreshMissing();
        return map;
    }

    // =================================================================================
    // Foot Sliding Measurement
    // =================================================================================
    FootSlideMetrics measureFootSliding(const SkeletonAsset& skel, const BoneMap& map,
                                        const AnimClipAsset& clip, f32 heightRatio, f32 speedRatio)
    {
        if (skel.bones.empty()) return {};
        SkeletonAsset workSkel = skel;
        std::vector<Vec3> restPos;
        std::vector<Quat> restRot;
        std::vector<Mat4> restMat;
        computeRestModel(workSkel, restPos, restRot, restMat);

        const f32 legLen = measureLegLength(map, restPos);
        const f32 fps = clip.frameRate > 1.0f ? clip.frameRate : 30.0f;
        const f32 dur = (std::max)(clip.duration, 1e-4f);
        const u32 numFrames = (std::max)(2u, static_cast<u32>(std::lround(dur * fps)) + 1u);
        const f32 dt = dur / static_cast<f32>(numFrames - 1);

        const i32 thighIdx[2] = { map.boneIndex(HumanoidBone::LeftThigh), map.boneIndex(HumanoidBone::RightThigh) };
        const i32 shinIdx[2]  = { map.boneIndex(HumanoidBone::LeftShin),  map.boneIndex(HumanoidBone::RightShin) };
        i32 footIdx[2]        = { map.boneIndex(HumanoidBone::LeftFoot),  map.boneIndex(HumanoidBone::RightFoot) };
        bool addedVirtual = false;
        for (u32 s = 0; s < 2; ++s)
        {
            if (footIdx[s] < 0 && thighIdx[s] >= 0 && shinIdx[s] >= 0)
            {
                const f32 shinLen = (restPos[static_cast<usize>(shinIdx[s])] - restPos[static_cast<usize>(thighIdx[s])]).length();
                BoneInfo vf{};
                vf.name         = s == 0 ? "_VirtualFootL" : "_VirtualFootR";
                vf.parentIndex  = shinIdx[s];
                vf.restPosition = restRot[static_cast<usize>(shinIdx[s])].conjugate().rotate(map.up * -shinLen);
                vf.restRotation = Quat::identity();
                vf.restScale    = { 1.0f, 1.0f, 1.0f };
                footIdx[s]      = static_cast<i32>(workSkel.bones.size());
                workSkel.bones.push_back(std::move(vf));
                addedVirtual = true;
            }
            else if (footIdx[s] < 0)
            {
                footIdx[s] = shinIdx[s];
            }
        }
        if (addedVirtual) computeRestModel(workSkel, restPos, restRot, restMat);
        if (footIdx[0] < 0 && footIdx[1] < 0) return {};

        const Quat qToCanon = basisToQuat(map.up, map.facing).conjugate();
        std::array<std::vector<Vec3>, 2> footPos;
        std::array<std::vector<u8>, 2> contacts;
        std::array<f32, 2> floorY{ 0.0f, 0.0f };
        std::array<Vec2, 2> belts{};
        for (u32 s = 0; s < 2; ++s)
        {
            if (footIdx[s] >= 0)
            {
                footPos[s].resize(numFrames);
                floorY[s] = qToCanon.rotate(restPos[static_cast<usize>(footIdx[s])]).y;
            }
        }

        Pose pose;
        AnimSampleCursor cursor;
        std::vector<Mat4> model;
        for (u32 f = 0; f < numFrames; ++f)
        {
            const f32 tm = (f + 1 == numFrames) ? (clip.looping ? dur * 0.99999f : dur) : dur * static_cast<f32>(f) / static_cast<f32>(numFrames - 1);
            sampleClipFast(workSkel, clip, tm, pose, &cursor);
            computeModelMatrices(workSkel, pose, model);
            for (u32 s = 0; s < 2; ++s)
                if (footIdx[s] >= 0) footPos[s][f] = qToCanon.rotate(model[static_cast<usize>(footIdx[s])].getTranslation());
        }

        for (u32 s = 0; s < 2; ++s)
        {
            if (footIdx[s] < 0) continue;
            belts[s] = detectFootContacts(footPos[s], floorY[s], legLen, dt, heightRatio, speedRatio, contacts[s]);
        }
        onGround(footPos, sharedBelt(belts), dt);
        return computeSlideMetricsFromTracks(footPos, contacts, floorY);
    }

    // =================================================================================
    // Humanoid Retargeting
    // =================================================================================
    bool retargetClip(const SkeletonAsset& srcSkel, const BoneMap& srcMapIn, const AnimClipAsset& srcClip,
                      const SkeletonAsset& dstSkel, const BoneMap& dstMapIn, const RetargetOptions& opt,
                      AnimClipAsset& outClip, RetargetReport* outReport)
    {
        RetargetReport rep{};
        auto finishErr = [&](std::string msg) -> bool {
            rep.ok = false;
            rep.error = std::move(msg);
            if (outReport) *outReport = rep;
            return false;
        };

        if (srcSkel.bones.empty() || dstSkel.bones.empty())
            return finishErr("Source or target skeleton has no bones");

        BoneMap srcMap = srcMapIn;
        BoneMap dstMap = dstMapIn;
        srcMap.resolveIndices(srcSkel);
        dstMap.resolveIndices(dstSkel);

        rep.sourceAverageConfidence = srcMap.averageConfidence();
        rep.targetAverageConfidence = dstMap.averageConfidence();
        rep.sourceMissing           = srcMap.missingCore;
        rep.targetMissing           = dstMap.missingCore;

        // Rest-pose FK for both skeletons (add virtual foot tips for 2-bone legs like Mannequin that terminate at Shin).
        SkeletonAsset workDstSkel = dstSkel;
        std::vector<Vec3> srcRestPos, dstRestPos;
        std::vector<Quat> srcRestRot, dstRestRot;
        std::vector<Mat4> srcRestMat, dstRestMat;
        computeRestModel(srcSkel, srcRestPos, srcRestRot, srcRestMat);
        computeRestModel(workDstSkel, dstRestPos, dstRestRot, dstRestMat);

        i32 dstFoot[2]        = { dstMap.boneIndex(HumanoidBone::LeftFoot),  dstMap.boneIndex(HumanoidBone::RightFoot) };
        const i32 dstThigh[2] = { dstMap.boneIndex(HumanoidBone::LeftThigh), dstMap.boneIndex(HumanoidBone::RightThigh) };
        const i32 dstShin[2]  = { dstMap.boneIndex(HumanoidBone::LeftShin),  dstMap.boneIndex(HumanoidBone::RightShin) };
        bool addedVirtualFoot = false;
        for (u32 s = 0; s < 2; ++s)
        {
            if (dstFoot[s] < 0 && dstThigh[s] >= 0 && dstShin[s] >= 0)
            {
                const f32 shinLen = (dstRestPos[static_cast<usize>(dstShin[s])] - dstRestPos[static_cast<usize>(dstThigh[s])]).length();
                BoneInfo vf{};
                vf.name         = s == 0 ? "_VirtualFootL" : "_VirtualFootR";
                vf.parentIndex  = dstShin[s];
                vf.restPosition = dstRestRot[static_cast<usize>(dstShin[s])].conjugate().rotate(dstMap.up * -shinLen);
                vf.restRotation = Quat::identity();
                vf.restScale    = { 1.0f, 1.0f, 1.0f };
                dstFoot[s]      = static_cast<i32>(workDstSkel.bones.size());
                workDstSkel.bones.push_back(std::move(vf));
                addedVirtualFoot = true;
            }
        }
        if (addedVirtualFoot) computeRestModel(workDstSkel, dstRestPos, dstRestRot, dstRestMat);

        const Quat qSrcFromCanon = basisToQuat(srcMap.up, srcMap.facing);
        const Quat qSrcToCanon   = qSrcFromCanon.conjugate();
        const Quat qDstFromCanon = basisToQuat(dstMap.up, dstMap.facing);
        const Quat qDstToCanon   = qDstFromCanon.conjugate();

        rep.sourceLegLength = measureLegLength(srcMap, srcRestPos);
        rep.targetLegLength = measureLegLength(dstMap, dstRestPos);
        rep.scaleRatio      = rep.sourceLegLength > 1e-4f ? (rep.targetLegLength / rep.sourceLegLength) : 1.0f;

        const f32 srcArmLen = measureArmLength(srcMap, srcRestPos);
        const f32 dstArmLen = measureArmLength(dstMap, dstRestPos);
        const f32 armScale  = srcArmLen > 1e-4f ? (dstArmLen / srcArmLen) : rep.scaleRatio;

        // Spine chains (ordered bottom to top).
        std::vector<i32> srcSpines, dstSpines;
        for (HumanoidBone r : { HumanoidBone::Spine1, HumanoidBone::Spine2, HumanoidBone::Spine3, HumanoidBone::Spine4 })
        {
            if (srcMap.boneIndex(r) >= 0) srcSpines.push_back(srcMap.boneIndex(r));
            if (dstMap.boneIndex(r) >= 0) dstSpines.push_back(dstMap.boneIndex(r));
        }
        auto isSpineRole = [](HumanoidBone r) {
            return r == HumanoidBone::Spine1 || r == HumanoidBone::Spine2 || r == HumanoidBone::Spine3 || r == HumanoidBone::Spine4;
        };

        // Map each target bone index -> its humanoid role (if any).
        std::vector<HumanoidBone> dstBoneToRole(workDstSkel.bones.size(), HumanoidBone::Count);
        std::vector<i32> dstBoneToSpineSlot(workDstSkel.bones.size(), -1);
        for (usize i = 0; i < kHumanoidBoneCount; ++i)
        {
            const auto role = static_cast<HumanoidBone>(i);
            const i32 db = dstMap.boneIndex(role);
            if (db >= 0 && static_cast<usize>(db) < dstSkel.bones.size())
            {
                dstBoneToRole[static_cast<usize>(db)] = role;
                if (srcMap.boneIndex(role) >= 0 && !isSpineRole(role)) ++rep.mappedBonePairs;
            }
        }
        for (usize k = 0; k < dstSpines.size(); ++k)
            dstBoneToSpineSlot[static_cast<usize>(dstSpines[k])] = static_cast<i32>(k);
        if (!srcSpines.empty() && !dstSpines.empty())
            rep.mappedBonePairs += static_cast<u32>(dstSpines.size());

        // Precompute canonical rest rotations and T-pose/A-pose limb rest-alignment offsets A[role].
        std::array<Quat, kHumanoidBoneCount> alignCanon;
        alignCanon.fill(Quat::identity());
        for (usize i = 0; i < kHumanoidBoneCount; ++i)
        {
            const auto role = static_cast<HumanoidBone>(i);
            const HumanoidBone childRole = limbChildRole(role);
            if (childRole == HumanoidBone::Count) continue;
            const i32 sb = srcMap.boneIndex(role), sc = srcMap.boneIndex(childRole);
            const i32 db = dstMap.boneIndex(role), dc = dstMap.boneIndex(childRole);
            if (sb < 0 || sc < 0 || db < 0 || dc < 0) continue;
            const Vec3 srcDir = qSrcToCanon.rotate(srcRestPos[sc] - srcRestPos[sb]).normalized();
            const Vec3 dstDir = qDstToCanon.rotate(dstRestPos[dc] - dstRestPos[db]).normalized();
            if (srcDir.lengthSq() > 0.5f && dstDir.lengthSq() > 0.5f)
            {
                const f32 dot = std::clamp(Vec3::dot(dstDir, srcDir), -1.0f, 1.0f);
                if (dot < 0.99985f)  // > ~1 deg difference (keeps self-retargeting exact identity!)
                    alignCanon[i] = quatFromTo(dstDir, srcDir);
            }
        }

        // Frame sampling grid.
        const f32 fps = opt.targetFrameRate > 1.0f ? opt.targetFrameRate : (srcClip.frameRate > 1.0f ? srcClip.frameRate : 30.0f);
        const f32 dur = (std::max)(srcClip.duration, 1e-4f);
        const u32 numFrames = (std::max)(2u, static_cast<u32>(std::lround(dur * fps)) + 1u);
        const f32 dt = dur / static_cast<f32>(numFrames - 1);

        // Identify leg & arm joints for IK.
        const i32 srcHips = srcMap.boneIndex(HumanoidBone::Hips);
        const i32 dstHips = dstMap.boneIndex(HumanoidBone::Hips);

        const i32 srcFoot[2] = { srcMap.boneIndex(HumanoidBone::LeftFoot), srcMap.boneIndex(HumanoidBone::RightFoot) };
        const bool canFootIk[2] = {
            opt.footIk && srcFoot[0] >= 0 && dstThigh[0] >= 0 && dstShin[0] >= 0 && dstFoot[0] >= 0,
            opt.footIk && srcFoot[1] >= 0 && dstThigh[1] >= 0 && dstShin[1] >= 0 && dstFoot[1] >= 0
        };

        const i32 srcHand[2] = { srcMap.boneIndex(HumanoidBone::LeftHand), srcMap.boneIndex(HumanoidBone::RightHand) };
        const i32 dstUpArm[2]   = { dstMap.boneIndex(HumanoidBone::LeftUpperArm), dstMap.boneIndex(HumanoidBone::RightUpperArm) };
        const i32 dstForearm[2] = { dstMap.boneIndex(HumanoidBone::LeftForearm),  dstMap.boneIndex(HumanoidBone::RightForearm) };
        const i32 dstHand[2]    = { dstMap.boneIndex(HumanoidBone::LeftHand),     dstMap.boneIndex(HumanoidBone::RightHand) };
        const bool canHandIk = opt.preserveHandDistance &&
            srcHand[0] >= 0 && srcHand[1] >= 0 &&
            dstUpArm[0] >= 0 && dstForearm[0] >= 0 && dstHand[0] >= 0 &&
            dstUpArm[1] >= 0 && dstForearm[1] >= 0 && dstHand[1] >= 0;

        // ---- Pass 1: Sample Source clip & perform raw common-space retargeting ------
        std::vector<Pose> dstPoses(numFrames);
        std::vector<f32> frameTimes(numFrames, 0.0f);
        std::array<std::vector<Vec3>, 2> srcFootCanonPos;
        std::array<std::vector<Vec3>, 2> dstFootBeforeCanonPos;
        std::vector<f32> srcHandDist(numFrames, 0.0f);

        for (u32 s = 0; s < 2; ++s)
        {
            srcFootCanonPos[s].resize(numFrames);
            dstFootBeforeCanonPos[s].resize(numFrames);
        }

        // Check whether target skeleton has valid rest foot/shin indices for metrics.
        const i32 srcMetricFoot[2] = {
            srcFoot[0] >= 0 ? srcFoot[0] : srcMap.boneIndex(HumanoidBone::LeftShin),
            srcFoot[1] >= 0 ? srcFoot[1] : srcMap.boneIndex(HumanoidBone::RightShin)
        };
        const i32 dstMetricFoot[2] = {
            dstFoot[0] >= 0 ? dstFoot[0] : dstShin[0],
            dstFoot[1] >= 0 ? dstFoot[1] : dstShin[1]
        };

        Pose srcPose;
        AnimSampleCursor srcCursor;
        std::vector<Mat4> srcModel, dstModel;
        std::vector<Quat> dstModelRot(workDstSkel.bones.size(), Quat::identity());

        // Check if hips moves significantly horizontally (auto-detect root motion if source clip doesn't flag it).
        Vec3 hipsStartCanon{}, hipsEndCanon{};

        for (u32 f = 0; f < numFrames; ++f)
        {
            const f32 tm = (f + 1 == numFrames) ? dur : dur * static_cast<f32>(f) / static_cast<f32>(numFrames - 1);
            const f32 sampleTm = (f + 1 == numFrames && srcClip.looping) ? (dur * 0.99999f) : tm;
            frameTimes[f] = tm;

            sampleClipFast(srcSkel, srcClip, sampleTm, srcPose, &srcCursor);
            computeModelMatrices(srcSkel, srcPose, srcModel);

            std::vector<Quat> srcModelRot(srcSkel.bones.size());
            for (usize i = 0; i < srcSkel.bones.size(); ++i) srcModelRot[i] = extractRotation(srcModel[i]);

            // Record source foot & hand positions in canonical space.
            for (u32 s = 0; s < 2; ++s)
            {
                if (srcMetricFoot[s] >= 0)
                    srcFootCanonPos[s][f] = qSrcToCanon.rotate(srcModel[static_cast<usize>(srcMetricFoot[s])].getTranslation());
            }
            if (canHandIk)
            {
                const Vec3 hl = srcModel[static_cast<usize>(srcHand[0])].getTranslation();
                const Vec3 hr = srcModel[static_cast<usize>(srcHand[1])].getTranslation();
                srcHandDist[f] = (hr - hl).length();
            }

            // Compute source canonical rotation delta for any source bone index.
            auto srcDeltaCanon = [&](i32 sb) -> Quat {
                const Quat rRest = qSrcToCanon * srcRestRot[static_cast<usize>(sb)];
                const Quat rAnim = qSrcToCanon * srcModelRot[static_cast<usize>(sb)];
                return (rAnim * rRest.conjugate()).normalized();
            };

            const Quat deltaHipsCanon = (srcHips >= 0) ? srcDeltaCanon(srcHips) : Quat::identity();

            // Precompute source spine canonical deltas for variable-spine interpolation.
            std::vector<Quat> srcSpineDeltas;
            srcSpineDeltas.reserve(srcSpines.size() + 1);
            srcSpineDeltas.push_back(deltaHipsCanon);
            for (i32 sb : srcSpines) srcSpineDeltas.push_back(srcDeltaCanon(sb));

            Pose& dp = dstPoses[f];
            dp.setRestPose(workDstSkel);
            dp.morphs = srcPose.morphs;
            dp.curves = srcPose.curves;

            // Evaluate target bones in topological order (parents always precede children).
            for (usize j = 0; j < workDstSkel.bones.size(); ++j)
            {
                const i32 parent = workDstSkel.bones[j].parentIndex;
                const Quat parentModelRot = (parent >= 0 && static_cast<usize>(parent) < j)
                    ? dstModelRot[static_cast<usize>(parent)]
                    : Quat::identity();

                const HumanoidBone role = dstBoneToRole[j];
                const i32 spineSlot = dstBoneToSpineSlot[j];

                if (spineSlot >= 0 && !srcSpines.empty())
                {
                    // Variable spine count mapping: sample source cumulative spine delta along u in (0, 1].
                    Quat dCanon = Quat::identity();
                    if (srcSpines.size() == dstSpines.size())
                    {
                        dCanon = srcSpineDeltas[static_cast<usize>(spineSlot) + 1];
                    }
                    else
                    {
                        const f32 v = static_cast<f32>(spineSlot + 1) / static_cast<f32>(dstSpines.size());
                        const f32 scaled = v * static_cast<f32>(srcSpines.size());
                        const usize idx0 = (std::min)(static_cast<usize>(std::floor(scaled)), srcSpines.size());
                        const usize idx1 = (std::min)(idx0 + 1, srcSpines.size());
                        const f32 alpha  = scaled - static_cast<f32>(idx0);
                        dCanon = (idx0 == idx1) ? srcSpineDeltas[idx0] : Quat::slerp(srcSpineDeltas[idx0], srcSpineDeltas[idx1], alpha);
                    }
                    const Quat dstCanonRest = qDstToCanon * dstRestRot[j];
                    const Quat dstCanonAnim = (dCanon * dstCanonRest).normalized();
                    const Quat targetModelR = (qDstFromCanon * dstCanonAnim).normalized();
                    dp.rotations[j] = (parentModelRot.conjugate() * targetModelR).normalized();
                    dstModelRot[j]  = targetModelR;
                }
                else if (role != HumanoidBone::Count && !isSpineRole(role) && srcMap.boneIndex(role) >= 0)
                {
                    const i32 sb = srcMap.boneIndex(role);
                    const Quat dCanon       = srcDeltaCanon(sb);
                    const Quat dstCanonRest = qDstToCanon * dstRestRot[j];
                    const Quat dstCanonAnim = (dCanon * alignCanon[static_cast<usize>(role)] * dstCanonRest).normalized();
                    const Quat targetModelR = (qDstFromCanon * dstCanonAnim).normalized();
                    dp.rotations[j] = (parentModelRot.conjugate() * targetModelR).normalized();
                    dstModelRot[j]  = targetModelR;

                    // Hips translation: scaled by leg length ratio in canonical space!
                    if (role == HumanoidBone::Hips)
                    {
                        const Vec3 srcHipsNow   = srcModel[static_cast<usize>(sb)].getTranslation();
                        const Vec3 srcHipsDisp  = qSrcToCanon.rotate(srcHipsNow - srcRestPos[static_cast<usize>(sb)]);
                        if (f == 0) hipsStartCanon = srcHipsDisp;
                        if (f + 1 == numFrames) hipsEndCanon = srcHipsDisp;
                        const Vec3 dstHipsModel = dstRestPos[j] + qDstFromCanon.rotate(srcHipsDisp * rep.scaleRatio);
                        if (parent >= 0)
                        {
                            // Convert model position into parent local space (rare if hips has a root parent).
                            const Mat4 parentInv = dstRestMat[static_cast<usize>(parent)].inverse();
                            dp.positions[j] = parentInv.transformPoint(dstHipsModel);
                        }
                        else
                        {
                            dp.positions[j] = dstHipsModel;
                        }
                    }
                }
                else
                {
                    // Unmapped bone: preserve rest pose!
                    dp.positions[j] = workDstSkel.bones[j].restPosition;
                    dp.rotations[j] = workDstSkel.bones[j].restRotation;
                    dp.scales[j]    = workDstSkel.bones[j].restScale;
                    dstModelRot[j]  = (parentModelRot * dp.rotations[j]).normalized();
                }
            }

            // Record pre-correction foot & hand metrics.
            computeModelMatrices(workDstSkel, dp, dstModel);
            for (u32 s = 0; s < 2; ++s)
            {
                if (dstMetricFoot[s] >= 0)
                    dstFootBeforeCanonPos[s][f] = qDstToCanon.rotate(dstModel[static_cast<usize>(dstMetricFoot[s])].getTranslation());
            }
            if (canHandIk)
            {
                const f32 curD = (dstModel[static_cast<usize>(dstHand[1])].getTranslation() -
                                  dstModel[static_cast<usize>(dstHand[0])].getTranslation()).length();
                const f32 wantD = srcHandDist[f] * armScale;
                rep.handDistanceErrorBefore = (std::max)(rep.handDistanceErrorBefore, std::abs(curD - wantD));
            }
        }

        // ---- Pass 2: Foot contact detection, scaled foot path, & Two-Bone Foot IK ---
        std::array<std::vector<u8>, 2> srcContacts;
        std::array<f32, 2> srcFloorAnkleY{ 0.0f, 0.0f };
        std::array<f32, 2> dstFloorAnkleY{ 0.0f, 0.0f };
        std::array<Vec2, 2> belts{};
        for (u32 s = 0; s < 2; ++s)
        {
            if (srcMetricFoot[s] >= 0)
            {
                srcFloorAnkleY[s] = qSrcToCanon.rotate(srcRestPos[static_cast<usize>(srcMetricFoot[s])]).y;
                f32 minClipY = 1e9f;
                for (const Vec3& p : srcFootCanonPos[s]) minClipY = (std::min)(minClipY, p.y);
                // If the clip stands slightly lower than rest pose, anchor floor to that minimum.
                if (minClipY < srcFloorAnkleY[s] - 0.005f) srcFloorAnkleY[s] = minClipY;
                belts[s] = detectFootContacts(srcFootCanonPos[s], srcFloorAnkleY[s], rep.sourceLegLength, dt,
                                   opt.footContactHeightRatio, opt.footContactSpeedRatio, srcContacts[s]);
            }
            if (dstMetricFoot[s] >= 0)
                dstFloorAnkleY[s] = qDstToCanon.rotate(dstRestPos[static_cast<usize>(dstMetricFoot[s])]).y;
        }

        const Vec2 belt = sharedBelt(belts) * rep.scaleRatio;  // of the target
        rep.groundSpeed = belt.length();
        onGround(dstFootBeforeCanonPos, belt, dt);
        rep.beforeCorrection = computeSlideMetricsFromTracks(dstFootBeforeCanonPos, srcContacts, dstFloorAnkleY);

        // Build target desired foot positions in canonical space (scaled from source path, ground-clamped, contact-locked).
        std::array<std::vector<Vec3>, 2> desiredFootCanon;
        for (u32 s = 0; s < 2; ++s)
        {
            if (!canFootIk[s]) continue;
            desiredFootCanon[s].resize(numFrames);
            const Vec3 srcRef = qSrcToCanon.rotate(srcRestPos[static_cast<usize>(srcFoot[s])]);
            const Vec3 dstRef = qDstToCanon.rotate(dstRestPos[static_cast<usize>(dstFoot[s])]);
            const f32 floorY  = dstFloorAnkleY[s];

            for (u32 f = 0; f < numFrames; ++f)
            {
                Vec3 q = dstRef + (srcFootCanonPos[s][f] - srcRef) * rep.scaleRatio;
                // Map height relative to source floor onto target floor (handles differing sole thicknesses!).
                const f32 hAboveSrcFloor = srcFootCanonPos[s][f].y - srcFloorAnkleY[s];
                q.y = floorY + hAboveSrcFloor * rep.scaleRatio;
                if (opt.clampFeetToGround && q.y < floorY) q.y = floorY;
                desiredFootCanon[s][f] = q - Vec3{ belt.x, 0.0f, belt.y } * (dt * static_cast<f32>(f));  // on the ground, until it is locked
            }

            if (opt.lockPlantedFeet && srcContacts[s].size() == numFrames)
            {
                // Determine if source clip is world-grounded (low horizontal speed during stance) vs treadmill.
                f32 avgStanceSpeed = 0.0f;
                u32 stanceSteps = 0;
                for (u32 f = 0; f + 1 < numFrames; ++f)
                {
                    if (srcContacts[s][f] && srcContacts[s][f + 1])
                    {
                        const f32 dx = desiredFootCanon[s][f + 1].x - desiredFootCanon[s][f].x;
                        const f32 dz = desiredFootCanon[s][f + 1].z - desiredFootCanon[s][f].z;
                        avgStanceSpeed += std::sqrt(dx * dx + dz * dz) / (std::max)(dt, 1e-5f);
                        ++stanceSteps;
                    }
                }
                const bool worldGrounded = (stanceSteps > 0) && ((avgStanceSpeed / static_cast<f32>(stanceSteps)) < rep.targetLegLength * 0.50f);

                if (worldGrounded)
                {
                    std::vector<Vec3> corrOffset(numFrames, Vec3{ 0, 0, 0 });
                    std::vector<u8> isLocked(numFrames, 0);
                    u32 f = 0;
                    while (f < numFrames)
                    {
                        if (!srcContacts[s][f]) { ++f; continue; }
                        const u32 start = f;
                        while (f < numFrames && srcContacts[s][f]) ++f;
                        const u32 end = f;
                        if (end - start < 2) continue;

                        Vec2 meanXZ{ 0.0f, 0.0f };
                        u32 coreCount = 0;
                        for (u32 k = start; k < end; ++k)
                        {
                            if (desiredFootCanon[s][k].y <= floorY + 0.005f * rep.targetLegLength)
                            {
                                meanXZ.x += desiredFootCanon[s][k].x;
                                meanXZ.y += desiredFootCanon[s][k].z;
                                ++coreCount;
                            }
                        }
                        if (coreCount == 0)
                        {
                            for (u32 k = start; k < end; ++k) { meanXZ.x += desiredFootCanon[s][k].x; meanXZ.y += desiredFootCanon[s][k].z; }
                            coreCount = end - start;
                        }
                        meanXZ = meanXZ / static_cast<f32>(coreCount);
                        for (u32 k = start; k < end; ++k)
                        {
                            corrOffset[k].x = meanXZ.x - desiredFootCanon[s][k].x;
                            corrOffset[k].z = meanXZ.y - desiredFootCanon[s][k].z;
                            // Never slam a lifting foot downward; clamp below-ground upward only.
                            corrOffset[k].y = desiredFootCanon[s][k].y < floorY ? (floorY - desiredFootCanon[s][k].y) : 0.0f;
                            isLocked[k] = 1;
                        }
                        // Smooth 2-frame blend-in/blend-out outside the contact window to prevent swing snap.
                        constexpr u32 kRamp = 2;
                        for (u32 r = 1; r <= kRamp && start >= r; ++r)
                        {
                            const u32 idx = start - r;
                            if (isLocked[idx]) break;
                            const f32 w = 1.0f - static_cast<f32>(r) / static_cast<f32>(kRamp + 1);
                            corrOffset[idx] = corrOffset[start] * (w * w * (3.0f - 2.0f * w));
                        }
                        for (u32 r = 0; r < kRamp && end + r < numFrames; ++r)
                        {
                            const u32 idx = end + r;
                            if (isLocked[idx]) break;
                            const f32 w = 1.0f - static_cast<f32>(r + 1) / static_cast<f32>(kRamp + 1);
                            corrOffset[idx] = corrOffset[end - 1] * (w * w * (3.0f - 2.0f * w));
                        }
                    }
                    for (u32 k = 0; k < numFrames; ++k)
                    {
                        desiredFootCanon[s][k] += corrOffset[k];
                        if (opt.clampFeetToGround && desiredFootCanon[s][k].y < floorY)
                            desiredFootCanon[s][k].y = floorY;
                    }
                }
            }
            for (u32 f = 0; f < numFrames; ++f) desiredFootCanon[s][f] += Vec3{ belt.x, 0.0f, belt.y } * (dt * static_cast<f32>(f));
        }

        // Apply Two-Bone Foot IK + optional Hand Distance IK on every frame.
        std::array<std::vector<Vec3>, 2> dstFootAfterCanonPos;
        for (u32 s = 0; s < 2; ++s) dstFootAfterCanonPos[s].resize(numFrames);

        // Where a foot is out of reach the hips come down. Known for the whole clip before any of it is used: frame by frame they would jump.
        std::vector<f32> drop(numFrames, 0.0f);
        for (u32 f = 0; f < numFrames && dstHips >= 0; ++f)
        {
            if (!canFootIk[0] && !canFootIk[1]) break;
            computeModelMatrices(workDstSkel, dstPoses[f], dstModel);
            for (u32 s = 0; s < 2; ++s)
            {
                if (!canFootIk[s]) continue;
                const Vec3 pThigh = dstModel[static_cast<usize>(dstThigh[s])].getTranslation(), pShin = dstModel[static_cast<usize>(dstShin[s])].getTranslation();
                const f32 reach = ((pShin - pThigh).length() + (dstModel[static_cast<usize>(dstFoot[s])].getTranslation() - pShin).length()) * 0.994f;
                const Vec3 hip = qDstToCanon.rotate(pThigh), d = desiredFootCanon[s][f] - hip;
                const f32 flatSq = d.x * d.x + d.z * d.z;
                if (d.length() <= reach || reach * reach <= flatSq) continue;
                const bool planted = f < srcContacts[s].size() && srcContacts[s][f] != 0;
                drop[f] = (std::max)(drop[f], (hip.y - desiredFootCanon[s][f].y - std::sqrt(reach * reach - flatSq)) * (planted ? 1.0f : 0.5f));
            }
            drop[f] = std::clamp(drop[f], 0.0f, rep.targetLegLength * 0.25f);
        }
        {
            // The most of the frames around, then their mean: never less than a frame needs. A loop goes on at its other end.
            const i32 n = static_cast<i32>(numFrames), around = (std::max)(1, static_cast<i32>(std::lround(0.07f / dt)));
            const auto at = [&](const std::vector<f32>& v, i32 i) { return srcClip.looping && n > 1 ? v[static_cast<usize>(((i % (n - 1)) + n - 1) % (n - 1))] : v[static_cast<usize>(std::clamp(i, 0, n - 1))]; };
            std::vector<f32> most(numFrames, 0.0f);
            for (i32 f = 0; f < n; ++f) for (i32 k = -around; k <= around; ++k) most[static_cast<usize>(f)] = (std::max)(most[static_cast<usize>(f)], at(drop, f + k));
            for (i32 f = 0; f < n; ++f)
            {
                f32 sum = 0.0f;
                for (i32 k = -around; k <= around; ++k) sum += at(most, f + k);
                drop[static_cast<usize>(f)] = sum / static_cast<f32>(2 * around + 1);
            }
        }

        const Vec3 dstForward = dstMap.facing.lengthSq() > 1e-6f ? dstMap.facing.normalized() : Vec3{ 0, 0, 1 };

        for (u32 f = 0; f < numFrames; ++f)
        {
            Pose& dp = dstPoses[f];
            if (canFootIk[0] || canFootIk[1])
            {
                if (dstHips >= 0 && drop[f] > 1e-5f)
                {
                    const i32 parent = workDstSkel.bones[static_cast<usize>(dstHips)].parentIndex;
                    const Vec3 down = qDstFromCanon.rotate({ 0.0f, -drop[f], 0.0f });
                    dp.positions[static_cast<usize>(dstHips)] += parent >= 0 ? dstRestMat[static_cast<usize>(parent)].inverse().transformVector(down) : down;
                }
                computeModelMatrices(workDstSkel, dp, dstModel);

                // Remember desired world foot orientation before thigh/shin IK turns the shin.
                Quat wantFootRot[2]{ Quat::identity(), Quat::identity() };
                Vec3 footTargetModel[2]{};
                Vec3 kneePoleModel[2]{};

                for (u32 s = 0; s < 2; ++s)
                {
                    if (!canFootIk[s]) continue;
                    wantFootRot[s]     = extractRotation(dstModel[static_cast<usize>(dstFoot[s])]);
                    footTargetModel[s] = qDstFromCanon.rotate(desiredFootCanon[s][f]);

                    const Vec3 pThigh = dstModel[static_cast<usize>(dstThigh[s])].getTranslation();
                    const Vec3 pShin  = dstModel[static_cast<usize>(dstShin[s])].getTranslation();
                    const Vec3 pFoot  = dstModel[static_cast<usize>(dstFoot[s])].getTranslation();
                    // Compute knee pole from post-FK knee bend (fall back to forward only when leg is nearly straight).
                    const Vec3 lineDir = (pFoot - pThigh).normalized();
                    Vec3 kneeOff = (pShin - pThigh) - lineDir * Vec3::dot(pShin - pThigh, lineDir);
                    if (kneeOff.lengthSq() < 1e-5f) kneeOff = dstForward;
                    else kneeOff = kneeOff.normalized();
                    kneePoleModel[s] = pThigh + kneeOff * 1.5f;

                }

                for (u32 s = 0; s < 2; ++s)
                {
                    if (!canFootIk[s]) continue;
                    computeModelMatrices(workDstSkel, dp, dstModel);
                    if ((footTargetModel[s] - dstModel[static_cast<usize>(dstFoot[s])].getTranslation()).lengthSq() < 1e-10f)
                        continue;
                    (void)solveTwoBoneIK(workDstSkel, dp, dstThigh[s], dstShin[s], dstFoot[s], footTargetModel[s], kneePoleModel[s], 1.0f);
                    computeModelMatrices(workDstSkel, dp, dstModel);
                    // Preserve foot world orientation cleanly for real foot bones!
                    if (dstFoot[s] < static_cast<i32>(dstSkel.bones.size()))
                    {
                        const Quat shinRot = extractRotation(dstModel[static_cast<usize>(dstShin[s])]);
                        dp.rotations[static_cast<usize>(dstFoot[s])] = (shinRot.conjugate() * wantFootRot[s]).normalized();
                    }
                }
            }

            // Optional Hand-to-Hand Distance Preservation (for two-handed carries/weapons).
            if (canHandIk)
            {
                computeModelMatrices(workDstSkel, dp, dstModel);
                const Vec3 pL = dstModel[static_cast<usize>(dstHand[0])].getTranslation();
                const Vec3 pR = dstModel[static_cast<usize>(dstHand[1])].getTranslation();
                const Vec3 span = pR - pL;
                const f32 curD = span.length();
                const f32 wantD = srcHandDist[f] * armScale;
                if (curD > 1e-4f && std::abs(curD - wantD) > 1e-4f)
                {
                    const Vec3 mid = (pL + pR) * 0.5f;
                    const Vec3 dir = span / curD;
                    const Vec3 targetL = mid - dir * (wantD * 0.5f);
                    const Vec3 targetR = mid + dir * (wantD * 0.5f);
                    const Vec3 targets[2] = { targetL, targetR };
                    for (u32 s = 0; s < 2; ++s)
                    {
                        const Quat wantHandRot = extractRotation(dstModel[static_cast<usize>(dstHand[s])]);
                        const Vec3 pSh  = dstModel[static_cast<usize>(dstUpArm[s])].getTranslation();
                        const Vec3 pElb = dstModel[static_cast<usize>(dstForearm[s])].getTranslation();
                        const Vec3 pHnd = dstModel[static_cast<usize>(dstHand[s])].getTranslation();
                        const Vec3 armDir = (pHnd - pSh).normalized();
                        Vec3 elbOff = (pElb - pSh) - armDir * Vec3::dot(pElb - pSh, armDir);
                        if (elbOff.lengthSq() < 1e-4f) elbOff = -dstForward + Vec3{ 0, -0.5f, 0 };
                        const Vec3 pole = pSh + elbOff.normalized() * 1.5f;
                        (void)solveTwoBoneIK(workDstSkel, dp, dstUpArm[s], dstForearm[s], dstHand[s], targets[s], pole, 1.0f);
                        computeModelMatrices(workDstSkel, dp, dstModel);
                        const Quat foreRot = extractRotation(dstModel[static_cast<usize>(dstForearm[s])]);
                        dp.rotations[static_cast<usize>(dstHand[s])] = (foreRot.conjugate() * wantHandRot).normalized();
                    }
                }
            }

            computeModelMatrices(workDstSkel, dp, dstModel);
            for (u32 s = 0; s < 2; ++s)
            {
                // Use tighter 2-frame tolerance on boundary frames so contact lock eliminates residual drift cleanly.
                if (dstMetricFoot[s] >= 0)
                    dstFootAfterCanonPos[s][f] = qDstToCanon.rotate(dstModel[static_cast<usize>(dstMetricFoot[s])].getTranslation());
            }
            if (canHandIk)
            {
                const f32 curD = (dstModel[static_cast<usize>(dstHand[1])].getTranslation() -
                                  dstModel[static_cast<usize>(dstHand[0])].getTranslation()).length();
                const f32 wantD = srcHandDist[f] * armScale;
                rep.handDistanceErrorAfter = (std::max)(rep.handDistanceErrorAfter, std::abs(curD - wantD));
            }
        }

        onGround(dstFootAfterCanonPos, belt, dt);
        rep.afterCorrection = computeSlideMetricsFromTracks(dstFootAfterCanonPos, srcContacts, dstFloorAnkleY);

        // ---- Pass 3: Pack retargeted poses into an ordinary AnimClipAsset -----------
        outClip = {};
        outClip.name      = opt.outputClipName.empty() ? (srcClip.name + " (retargeted)") : opt.outputClipName;
        outClip.duration  = dur;
        outClip.frameRate = fps;
        outClip.looping   = srcClip.looping;
        const Vec3 netHipsHoriz{ hipsEndCanon.x - hipsStartCanon.x, 0.0f, hipsEndCanon.z - hipsStartCanon.z };
        outClip.rootMotion  = srcClip.rootMotion || (netHipsHoriz.length() > rep.sourceLegLength * 0.25f);
        outClip.rootMotionY = srcClip.rootMotionY;
        outClip.rootBone    = (dstHips >= 0) ? dstSkel.bones[static_cast<usize>(dstHips)].name : std::string{};
        outClip.morphs      = srcClip.morphs;
        outClip.events      = srcClip.events;
        outClip.curves      = srcClip.curves;

        // Add foot-contact curves for gameplay/VFX consumers (footsteps, snow trails, audio).
        for (u32 s = 0; s < 2; ++s)
        {
            if (srcContacts[s].size() != numFrames) continue;
            FloatCurve fc{};
            fc.name = s == 0 ? "FootContactL" : "FootContactR";
            fc.hash = morphHash(fc.name);
            fc.keys.reserve(numFrames);
            for (u32 f = 0; f < numFrames; ++f)
                fc.keys.push_back({ frameTimes[f], srcContacts[s][f] ? 1.0f : 0.0f });
            outClip.curves.push_back(std::move(fc));
        }

        const usize bn = dstSkel.bones.size();
        outClip.tracks.reserve(bn);
        for (usize j = 0; j < bn; ++j)
        {
            const BoneInfo& rest = dstSkel.bones[j];
            BoneTrack bt{};
            bt.boneIndex = static_cast<i32>(j);
            bt.boneName  = rest.name;
            bt.positions.reserve(numFrames);
            bt.rotations.reserve(numFrames);

            bool posMoved = false, rotMoved = false;
            Quat prevQ = rest.restRotation;
            for (u32 f = 0; f < numFrames; ++f)
            {
                const Vec3 p = dstPoses[f].positions[j];
                Quat q = dstPoses[f].rotations[j].normalized();
                if (f > 0 && (prevQ.x * q.x + prevQ.y * q.y + prevQ.z * q.z + prevQ.w * q.w) < 0.0f)
                {
                    q.x = -q.x; q.y = -q.y; q.z = -q.z; q.w = -q.w;
                }
                prevQ = q;
                if ((p - rest.restPosition).lengthSq() > 1e-10f) posMoved = true;
                const f32 qDot = std::abs(q.x * rest.restRotation.x + q.y * rest.restRotation.y + q.z * rest.restRotation.z + q.w * rest.restRotation.w);
                if (1.0f - qDot > 1e-7f) rotMoved = true;
                bt.positions.push_back({ frameTimes[f], p });
                bt.rotations.push_back({ frameTimes[f], q });
            }

            if (!posMoved && !rotMoved && static_cast<i32>(j) != dstHips) continue;
            if (!posMoved) bt.positions.clear();
            if (!rotMoved) bt.rotations.clear();
            if (bt.positions.empty() && bt.rotations.empty()) bt.positions.push_back({ 0.0f, rest.restPosition });
            outClip.tracks.push_back(std::move(bt));
        }

        if (opt.compressOutput)
        {
            rep.compression = compressAnimClip(outClip, &dstSkel, opt.compressionToleranceMeters);
        }

        rep.ok = true;
        if (outReport) *outReport = rep;
        return true;
    }

    // =================================================================================
    // Utilities
    // =================================================================================
    std::string makeUniqueClipFilePath(const std::string& dir, const std::string& baseName)
    {
        std::string safe;
        safe.reserve(baseName.size());
        for (char c : baseName)
        {
            const bool bad = (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
                              c == '"' || c == '<' || c == '>' || c == '|' || static_cast<unsigned char>(c) < 32);
            safe.push_back(bad ? '_' : c);
        }
        while (!safe.empty() && (safe.back() == ' ' || safe.back() == '.')) safe.pop_back();
        if (safe.empty()) safe = "RetargetedClip";

        std::error_code ec;
        const std::filesystem::path folder(dir);
        std::filesystem::create_directories(folder, ec);
        std::filesystem::path cand = folder / (safe + ".achanim");
        if (!std::filesystem::exists(cand, ec)) return cand.generic_string();
        for (u32 i = 1; i < 100000; ++i)
        {
            cand = folder / std::format("{}_{}.achanim", safe, i);
            if (!std::filesystem::exists(cand, ec)) return cand.generic_string();
        }
        return (folder / (safe + "_new.achanim")).generic_string();
    }

    u64 findBestSkeletonForClip(const AssetDatabase& assets, const AnimClipAsset& clip)
    {
        u64 bestId = 0;
        u32 bestHits = 0;
        const usize trackCount = clip.compressed.valid ? clip.compressed.tracks.size() : clip.tracks.size();
        for (u64 sid : assets.skeletons())
        {
            const SkeletonAsset* skel = assets.skeleton(sid);
            if (!skel || skel->bones.empty()) continue;
            u32 hits = 0;
            if (clip.compressed.valid)
            {
                for (const CompressedTrack& tr : clip.compressed.tracks)
                    if (!tr.boneName.empty() && skel->findBone(tr.boneName) >= 0) ++hits;
            }
            else
            {
                for (const BoneTrack& tr : clip.tracks)
                    if (!tr.boneName.empty() && skel->findBone(tr.boneName) >= 0) ++hits;
            }
            if (hits > bestHits || (hits == bestHits && hits > 0 && bestId == 0))
            {
                bestHits = hits;
                bestId   = sid;
            }
        }
        if (bestId == 0 && trackCount > 0 && !assets.skeletons().empty())
            bestId = assets.skeletons().front();
        return bestId;
    }

    // =================================================================================
    // Synthetic glTF 2.0 Generator (for Demo, CLI tests, and T22.5 Self-Tests)
    // =================================================================================
    namespace
    {
        std::string base64Encode(const std::vector<u8>& bin)
        {
            static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve(((bin.size() + 2) / 3) * 4);
            for (usize i = 0; i < bin.size(); i += 3)
            {
                const u32 b0 = bin[i];
                const u32 b1 = (i + 1 < bin.size()) ? bin[i + 1] : 0u;
                const u32 b2 = (i + 2 < bin.size()) ? bin[i + 2] : 0u;
                const u32 v = (b0 << 16) | (b1 << 8) | b2;
                out.push_back(kDigits[(v >> 18) & 63u]);
                out.push_back(kDigits[(v >> 12) & 63u]);
                out.push_back(i + 1 < bin.size() ? kDigits[(v >> 6) & 63u] : '=');
                out.push_back(i + 2 < bin.size() ? kDigits[v & 63u] : '=');
            }
            return out;
        }

        // Helper to write valid glTF 2.0 files with embedded base64 binary buffer.
        struct SyntheticGltfSpec
        {
            enum class Naming { Mixamo, Numbered, Rigify, Vrm, Unnamed };
            Naming naming{ Naming::Mixamo };
            f32 heightScale{ 1.5f };      // 1.0 ~= 1.6 m creature height
            f32 thighRatio{ 0.56f };      // fraction of leg length in thigh (Creature is ~0.496)
            f32 hipWidthScale{ 1.35f };   // wider/narrower pelvis vs Creature's 0.095 m
            bool tPose{ true };           // true = T-pose (arms horizontal), false = A-pose (arms 45 deg down)
            u32 spineCount{ 2 };          // 1..4 spine bones
            bool zUpParent{ true };       // wrap skeleton in a Z-up -> Y-up parent node
            f32 parentScale{ 0.01f };     // non-unit scale on Armature parent node (e.g. 0.01 cm -> m)
            bool insertMidHelper{ true }; // insert non-joint helper node between Hips and Spine1
            bool includeSkin{ true };     // false = mesh-less & skin-less clip-only glTF!
            bool asymmetricLeftRaise{ false };  // raises left arm & steps left leg for Left-stays-Left test
            bool twoHandCarry{ false };   // holds hands at fixed separation for hand-distance preservation test
            f32 walkDuration{ 1.1f };
            f32 walkStrideFactor{ 1.15f };  // stride = walkStrideFactor * legLength
            std::string clipName{ "Walk" };
            std::string interpMode{ "LINEAR" };  // "LINEAR", "STEP", "CUBICSPLINE"
        };

        struct GltfBinPacker
        {
            std::vector<u8> bytes;
            JsonValue::Array bufferViews;
            JsonValue::Array accessors;

            u32 pushFloats(const std::vector<f32>& data, const char* type, u32 comps)
            {
                while (bytes.size() % 4) bytes.push_back(0);
                const u32 off = static_cast<u32>(bytes.size());
                const u32 len = static_cast<u32>(data.size() * 4);
                bytes.resize(off + len);
                if (len) std::memcpy(bytes.data() + off, data.data(), len);
                const u32 bvIdx = static_cast<u32>(bufferViews.size());
                JsonValue::Object bv;
                bv["buffer"] = 0; bv["byteOffset"] = static_cast<i32>(off); bv["byteLength"] = static_cast<i32>(len);
                bufferViews.emplace_back(std::move(bv));

                const u32 accIdx = static_cast<u32>(accessors.size());
                JsonValue::Object acc;
                acc["bufferView"] = static_cast<i32>(bvIdx);
                acc["componentType"] = 5126;
                acc["count"] = static_cast<i32>(data.size() / comps);
                acc["type"] = type;
                accessors.emplace_back(std::move(acc));
                return accIdx;
            }
        };

        // Solves a 2-bone leg in Y-up glTF RH space (Left at +X, Right at -X, Forward at +Z) so feet are planted 100% accurately!
        void solveRhLegIk(const Vec3& pHip, f32 lenA, f32 lenB, const Vec3& targetAnkle, const Vec3& restThighDir, const Vec3& restShinDir,
                          Quat& outThighRot, Quat& outShinRot)
        {
            const Vec3 toT = targetAnkle - pHip;
            const f32 maxR = (lenA + lenB) * 0.998f;
            const f32 minR = std::abs(lenA - lenB) + 0.005f;
            const f32 dist = std::clamp(toT.length(), minR, maxR);
            const Vec3 aim = toT.lengthSq() > 1e-8f ? toT.normalized() : Vec3{ 0, -1, 0 };
            const f32 cosA = std::clamp((lenA * lenA + dist * dist - lenB * lenB) / (2.0f * lenA * dist), -1.0f, 1.0f);
            const f32 sinA = std::sqrt((std::max)(0.0f, 1.0f - cosA * cosA));
            // Knee bends forward (+Z in glTF RH space).
            Vec3 pole = Vec3{ 0, 0, 1 } - aim * Vec3::dot({ 0, 0, 1 }, aim);
            if (pole.lengthSq() < 1e-6f) pole = { 0, 0, 1 };
            pole = pole.normalized();
            const Vec3 knee = pHip + aim * (lenA * cosA) + pole * (lenA * sinA);
            const Vec3 ankle = pHip + aim * dist;

            const Vec3 wantThigh = (knee - pHip).normalized();
            const Vec3 wantShin  = (ankle - knee).normalized();
            outThighRot = quatFromTo(restThighDir, wantThigh);
            const Vec3 curShin = outThighRot.rotate(restShinDir);
            const Quat worldShin = quatFromTo(curShin, wantShin) * outThighRot;
            outShinRot = (outThighRot.conjugate() * worldShin).normalized();
        }

        // Builds a complete glTF 2.0 JSON document for one or two synthetic humanoid specs.
        std::string buildSyntheticGltfJson(const std::vector<SyntheticGltfSpec>& specs)
        {
            GltfBinPacker pack;
            JsonValue::Array nodesArr;
            JsonValue::Array skinsArr;
            JsonValue::Array animsArr;
            JsonValue::Array rootNodes;

            for (usize si = 0; si < specs.size(); ++si)
            {
                const SyntheticGltfSpec& sp = specs[si];
                const f32 S = sp.heightScale;
                const f32 invP = sp.parentScale > 1e-5f ? (1.0f / sp.parentScale) : 1.0f;

                // Node naming table per style.
                auto bName = [&](const char* key, u32 idx = 0) -> std::string {
                    if (sp.naming == SyntheticGltfSpec::Naming::Unnamed) return std::format("J_{}_{:02d}", si, idx);
                    const std::string k(key);
                    if (sp.naming == SyntheticGltfSpec::Naming::Mixamo)
                    {
                        if (k == "Hips") return "mixamorig:Hips";
                        if (k == "Spine1") return "mixamorig:Spine";
                        if (k == "Spine2") return "mixamorig:Spine1";
                        if (k == "Spine3") return "mixamorig:Spine2";
                        if (k == "Spine4") return "mixamorig:Spine3";
                        if (k == "Neck") return "mixamorig:Neck";
                        if (k == "Head") return "mixamorig:Head";
                        if (k == "LClav") return "mixamorig:LeftShoulder";
                        if (k == "LUpArm") return "mixamorig:LeftArm";
                        if (k == "LFore") return "mixamorig:LeftForeArm";
                        if (k == "LHand") return "mixamorig:LeftHand";
                        if (k == "RClav") return "mixamorig:RightShoulder";
                        if (k == "RUpArm") return "mixamorig:RightArm";
                        if (k == "RFore") return "mixamorig:RightForeArm";
                        if (k == "RHand") return "mixamorig:RightHand";
                        if (k == "LThigh") return "mixamorig:LeftUpLeg";
                        if (k == "LShin") return "mixamorig:LeftLeg";
                        if (k == "LFoot") return "mixamorig:LeftFoot";
                        if (k == "LToe") return "mixamorig:LeftToeBase";
                        if (k == "RThigh") return "mixamorig:RightUpLeg";
                        if (k == "RShin") return "mixamorig:RightLeg";
                        if (k == "RFoot") return "mixamorig:RightFoot";
                        if (k == "RToe") return "mixamorig:RightToeBase";
                    }
                    else if (sp.naming == SyntheticGltfSpec::Naming::Numbered)
                    {
                        if (k == "Hips") return "pelvis";
                        if (k == "Spine1") return "spine_01";
                        if (k == "Spine2") return "spine_02";
                        if (k == "Spine3") return "spine_03";
                        if (k == "Spine4") return "spine_04";
                        if (k == "Neck") return "neck_01";
                        if (k == "Head") return "head";
                        if (k == "LClav") return "clavicle_l";
                        if (k == "LUpArm") return "upperarm_l";
                        if (k == "LFore") return "lowerarm_l";
                        if (k == "LHand") return "hand_l";
                        if (k == "RClav") return "clavicle_r";
                        if (k == "RUpArm") return "upperarm_r";
                        if (k == "RFore") return "lowerarm_r";
                        if (k == "RHand") return "hand_r";
                        if (k == "LThigh") return "thigh_l";
                        if (k == "LShin") return "calf_l";
                        if (k == "LFoot") return "foot_l";
                        if (k == "LToe") return "ball_l";
                        if (k == "RThigh") return "thigh_r";
                        if (k == "RShin") return "calf_r";
                        if (k == "RFoot") return "foot_r";
                        if (k == "RToe") return "ball_r";
                    }
                    else if (sp.naming == SyntheticGltfSpec::Naming::Rigify)
                    {
                        if (k == "Hips") return "DEF-pelvis";
                        if (k == "Spine1") return "DEF-spine.001";
                        if (k == "Spine2") return "DEF-spine.002";
                        if (k == "Spine3") return "DEF-spine.003";
                        if (k == "Spine4") return "DEF-chest";
                        if (k == "Neck") return "DEF-neck";
                        if (k == "Head") return "DEF-head";
                        if (k == "LClav") return "DEF-shoulder.L";
                        if (k == "LUpArm") return "DEF-upper_arm.L";
                        if (k == "LFore") return "DEF-forearm.L";
                        if (k == "LHand") return "DEF-hand.L";
                        if (k == "RClav") return "DEF-shoulder.R";
                        if (k == "RUpArm") return "DEF-upper_arm.R";
                        if (k == "RFore") return "DEF-forearm.R";
                        if (k == "RHand") return "DEF-hand.R";
                        if (k == "LThigh") return "DEF-thigh.L";
                        if (k == "LShin") return "DEF-shin.L";
                        if (k == "LFoot") return "DEF-foot.L";
                        if (k == "LToe") return "DEF-toe.L";
                        if (k == "RThigh") return "DEF-thigh.R";
                        if (k == "RShin") return "DEF-shin.R";
                        if (k == "RFoot") return "DEF-foot.R";
                        if (k == "RToe") return "DEF-toe.R";
                    }
                    else // VRM
                    {
                        if (k == "Hips") return "J_Bip_C_Hips";
                        if (k == "Spine1") return "J_Bip_C_Spine";
                        if (k == "Spine2") return "J_Bip_C_Chest";
                        if (k == "Spine3") return "J_Bip_C_UpperChest";
                        if (k == "Spine4") return "J_Bip_C_Spine4";
                        if (k == "Neck") return "J_Bip_C_Neck";
                        if (k == "Head") return "J_Bip_C_Head";
                        if (k == "LClav") return "J_Bip_L_Shoulder";
                        if (k == "LUpArm") return "J_Bip_L_UpperArm";
                        if (k == "LFore") return "J_Bip_L_LowerArm";
                        if (k == "LHand") return "J_Bip_L_Hand";
                        if (k == "RClav") return "J_Bip_R_Shoulder";
                        if (k == "RUpArm") return "J_Bip_R_UpperArm";
                        if (k == "RFore") return "J_Bip_R_LowerArm";
                        if (k == "RHand") return "J_Bip_R_Hand";
                        if (k == "LThigh") return "J_Bip_L_UpperLeg";
                        if (k == "LShin") return "J_Bip_L_LowerLeg";
                        if (k == "LFoot") return "J_Bip_L_Foot";
                        if (k == "LToe") return "J_Bip_L_ToeBase";
                        if (k == "RThigh") return "J_Bip_R_UpperLeg";
                        if (k == "RShin") return "J_Bip_R_LowerLeg";
                        if (k == "RFoot") return "J_Bip_R_Foot";
                        if (k == "RToe") return "J_Bip_R_ToeBase";
                    }
                    return k;
                };

                // Build skeleton joints in Y-up glTF RH space (Left = +X, Right = -X, Up = +Y, Forward = +Z).
                // Proportions intentionally differ from Acheron's Creature (different thigh/shin ratio, hip width, ankle height).
                struct BoneBuild { std::string name; i32 parent{ -1 }; Vec3 worldPos{}; };
                std::vector<BoneBuild> bones;
                auto addB = [&](const char* key, i32 p, Vec3 wp) -> i32 {
                    const i32 idx = static_cast<i32>(bones.size());
                    bones.push_back({ bName(key, static_cast<u32>(idx)), p, wp });
                    return idx;
                };

                const f32 hipsY  = 0.92f * S;
                const f32 thighY = 0.86f * S;
                const f32 ankleY = 0.08f * S;
                const f32 legLen = thighY - ankleY;  // 0.78 * S
                const f32 kneeY  = thighY - legLen * sp.thighRatio;
                const f32 toeY   = 0.025f * S;

                const i32 bHips = addB("Hips", -1, { 0, hipsY, 0 });
                const u32 sc = std::clamp(sp.spineCount, 1u, 4u);
                i32 prevSpine = bHips;
                const f32 torsoBot = 1.00f * S, torsoTop = 1.32f * S;
                static const char* kSpKeys[4] = { "Spine1", "Spine2", "Spine3", "Spine4" };
                for (u32 k = 0; k < sc; ++k)
                {
                    const f32 u = (sc == 1) ? 1.0f : static_cast<f32>(k) / static_cast<f32>(sc - 1);
                    prevSpine = addB(kSpKeys[k], prevSpine, { 0, torsoBot + (torsoTop - torsoBot) * u, 0 });
                }
                const i32 bChest = prevSpine;
                const i32 bNeck  = addB("Neck", bChest, { 0, 1.44f * S, 0 });
                const i32 bHead  = addB("Head", bNeck,  { 0, 1.54f * S, 0.02f * S });
                (void)bHead;

                // Arms: T-pose (0 deg down) or A-pose (45 deg down). In glTF RH, Left = +X, Right = -X.
                const f32 armDrop = sp.tPose ? 0.0f : (45.0f * kDegToRad);
                const f32 cA = std::cos(armDrop), sA = std::sin(armDrop);
                const f32 upArmL = 0.28f * S, foreL = 0.26f * S;

                auto addArm = [&](f32 sx, const char* cK, const char* uK, const char* fK, const char* hK) {
                    const i32 c = addB(cK, bChest, { sx * 0.05f * S, 1.38f * S, 0 });
                    const Vec3 sh{ sx * 0.19f * S, 1.38f * S, 0 };
                    const i32 u = addB(uK, c, sh);
                    const Vec3 el = sh + Vec3{ sx * upArmL * cA, -upArmL * sA, 0 };
                    const i32 f = addB(fK, u, el);
                    const Vec3 wr = el + Vec3{ sx * foreL * cA, -foreL * sA, 0.02f * S };
                    const i32 h = addB(hK, f, wr);
                    return std::array<i32, 4>{ c, u, f, h };
                };
                const auto armL = addArm(+1.0f, "LClav", "LUpArm", "LFore", "LHand");
                const auto armR = addArm(-1.0f, "RClav", "RUpArm", "RFore", "RHand");

                auto addLeg = [&](f32 sx, const char* tK, const char* sK, const char* fK, const char* oK) {
                    const f32 hx = sx * 0.11f * sp.hipWidthScale * S;
                    const i32 t = addB(tK, bHips, { hx, thighY, 0 });
                    const i32 s = addB(sK, t,     { hx, kneeY, 0.015f * S });
                    const i32 f = addB(fK, s,     { hx, ankleY, -0.01f * S });
                    const i32 o = addB(oK, f,     { hx, toeY, 0.12f * S });
                    return std::array<i32, 4>{ t, s, f, o };
                };
                const auto legL = addLeg(+1.0f, "LThigh", "LShin", "LFoot", "LToe");
                const auto legR = addLeg(-1.0f, "RThigh", "RShin", "RFoot", "RToe");

                // Coordinate transform from Y-up metres (glTF RH) into Armature-local space (optional Z-up + cm scale).
                // Armature node applies: qArm = Rx(-90 deg) if zUpParent (maps Z-up to Y-up, -Y to +Z), scale = parentScale.
                const Quat qArm = sp.zUpParent ? Quat::fromAxisAngle({ 1, 0, 0 }, -kHalfPi) : Quat::identity();
                const Quat qToArmLocal = qArm.conjugate();
                auto toArmPos = [&](const Vec3& p) { return qToArmLocal.rotate(p) * invP; };
                auto toArmRot = [&](const Quat& r) { return (qToArmLocal * r * qArm).normalized(); };

                // Create Armature parent node.
                const u32 armNodeIdx = static_cast<u32>(nodesArr.size());
                rootNodes.emplace_back(static_cast<i32>(armNodeIdx));
                {
                    JsonValue::Object n;
                    n["name"] = std::format("Armature_{}", si);
                    if (sp.zUpParent)
                        n["rotation"] = JsonValue::Array{ qArm.x, qArm.y, qArm.z, qArm.w };
                    if (std::abs(sp.parentScale - 1.0f) > 1e-5f)
                        n["scale"] = JsonValue::Array{ sp.parentScale, sp.parentScale, sp.parentScale };
                    nodesArr.emplace_back(std::move(n));
                }

                // Optionally insert a static intermediate helper node between Hips and Spine1!
                i32 midHelperNode = -1;
                std::vector<u32> boneToNode(bones.size(), 0);
                std::vector<std::vector<u32>> nodeChildren(nodesArr.size() + bones.size() + 2);

                const u32 firstBoneNode = static_cast<u32>(nodesArr.size());
                for (usize b = 0; b < bones.size(); ++b)
                {
                    boneToNode[b] = firstBoneNode + static_cast<u32>(b);
                    JsonValue::Object n;
                    n["name"] = bones[b].name;
                    const Vec3 localYup = (bones[b].parent >= 0)
                        ? (bones[b].worldPos - bones[static_cast<usize>(bones[b].parent)].worldPos)
                        : bones[b].worldPos;
                    Vec3 t = toArmPos(localYup);
                    // If b == 1 (Spine1) and insertMidHelper, split offset across helper + Spine1.
                    if (b == 1 && sp.insertMidHelper) t = t * 0.5f;
                    n["translation"] = JsonValue::Array{ t.x, t.y, t.z };
                    nodesArr.emplace_back(std::move(n));
                }
                if (sp.insertMidHelper && bones.size() > 1)
                {
                    midHelperNode = static_cast<i32>(nodesArr.size());
                    const Vec3 half = toArmPos(bones[1].worldPos - bones[0].worldPos) * 0.5f;
                    JsonValue::Object hn;
                    hn["name"] = std::format("SpineHelper_{}", si);
                    hn["translation"] = JsonValue::Array{ half.x, half.y, half.z };
                    nodesArr.emplace_back(std::move(hn));
                }

                // Wire children arrays on nodesArr.
                std::vector<std::vector<u32>> chList(nodesArr.size());
                chList[armNodeIdx].push_back(boneToNode[0]);
                for (usize b = 1; b < bones.size(); ++b)
                {
                    if (b == 1 && midHelperNode >= 0)
                    {
                        chList[boneToNode[0]].push_back(static_cast<u32>(midHelperNode));
                        chList[static_cast<u32>(midHelperNode)].push_back(boneToNode[1]);
                    }
                    else
                    {
                        chList[boneToNode[static_cast<usize>(bones[b].parent)]].push_back(boneToNode[b]);
                    }
                }
                for (usize ni = 0; ni < nodesArr.size(); ++ni)
                {
                    if (chList[ni].empty()) continue;
                    JsonValue::Array ca;
                    for (u32 c : chList[ni]) ca.emplace_back(static_cast<i32>(c));
                    // Rebuild node object with children.
                    JsonValue::Object copy = nodesArr[ni].asObject();
                    copy["children"] = std::move(ca);
                    nodesArr[ni] = JsonValue(std::move(copy));
                }

                // Skin (optional; omit for skin-less / mesh-less test!).
                if (sp.includeSkin)
                {
                    std::vector<f32> ibmData;
                    ibmData.reserve(bones.size() * 16);
                    for (usize b = 0; b < bones.size(); ++b)
                    {
                        // World matrix in glTF RH is pure translation by bones[b].worldPos, scaled by parentScale & rotated by qArm.
                        // Inverse bind matrix maps mesh vertex (Y-up metres) -> joint local (Armature-local units).
                        // v_local = (v_world - worldPos) * invP rotated by qToArmLocal.
                        const Mat4 jointWorld = Mat4::trs(bones[b].worldPos, qArm, Vec3{ sp.parentScale, sp.parentScale, sp.parentScale });
                        const Mat4 ibm = jointWorld.inverse();
                        for (int k = 0; k < 16; ++k) ibmData.push_back((&ibm.m._11)[k]);
                    }
                    const u32 ibmAcc = pack.pushFloats(ibmData, "MAT4", 16);
                    JsonValue::Object sk;
                    sk["name"] = std::format("Skeleton_{}", si);
                    sk["inverseBindMatrices"] = static_cast<i32>(ibmAcc);
                    JsonValue::Array ja;
                    for (u32 bn : boneToNode) ja.emplace_back(static_cast<i32>(bn));
                    sk["joints"] = std::move(ja);
                    skinsArr.emplace_back(std::move(sk));
                }

                // ---- Build a physically planted walk animation in Y-up RH space -----
                constexpr u32 kFrames = 37;  // 36 intervals over walkDuration (~33 fps)
                const f32 dur = sp.walkDuration;
                const f32 stride = legLen * sp.walkStrideFactor;
                const f32 speed  = stride / dur;
                const f32 lift   = 0.11f * S;
                const f32 hipDrop = 0.065f * S;
                const f32 hipBob  = 0.015f * S;

                std::vector<f32> times(kFrames);
                std::vector<Vec3> hipsT(kFrames);
                std::unordered_map<i32, std::vector<Quat>> boneR;

                const Vec3 restThighDirL = (bones[legL[1]].worldPos - bones[legL[0]].worldPos).normalized();
                const Vec3 restShinDirL  = (bones[legL[2]].worldPos - bones[legL[1]].worldPos).normalized();
                const Vec3 restThighDirR = (bones[legR[1]].worldPos - bones[legR[0]].worldPos).normalized();
                const Vec3 restShinDirR  = (bones[legR[2]].worldPos - bones[legR[1]].worldPos).normalized();

                const f32 lenA = (bones[legL[1]].worldPos - bones[legL[0]].worldPos).length();
                const f32 lenB = (bones[legL[2]].worldPos - bones[legL[1]].worldPos).length();

                // Foot world trajectory in glTF RH (+Z forward):
                // Each foot spends duty = 0.55 of the cycle planted at a FIXED world Z, then swings forward by `stride`.
                constexpr f32 kDuty = 0.55f;
                auto footWorldAt = [&](f32 t, f32 phaseOff, f32 footX) -> std::pair<Vec3, f32> {
                    const f32 cyc = t / dur + phaseOff;
                    const f32 cycleNum = std::floor(cyc);
                    const f32 ph = cyc - cycleNum;
                    // Center of stance on cycle k is at z = (k + 0.5*kDuty) * stride - phaseOff*stride
                    const f32 zStance0 = (cycleNum + 0.25f - phaseOff) * stride;
                    const f32 zStance1 = zStance0 + stride;
                    if (ph < kDuty)
                    {
                        const f32 u = ph / kDuty;
                        // Subtle heel-strike (-10 deg) -> flat (0 deg) -> toe-off (+18 deg)
                        f32 pitch = 0.0f;
                        if (u < 0.2f) pitch = -10.0f * (1.0f - u / 0.2f);
                        else if (u > 0.7f) pitch = 18.0f * ((u - 0.7f) / 0.3f);
                        return { Vec3{ footX, ankleY, zStance0 }, pitch * kDegToRad };
                    }
                    const f32 w = (ph - kDuty) / (1.0f - kDuty);
                    const f32 sm = w * w * (3.0f - 2.0f * w);
                    const f32 z = zStance0 + (zStance1 - zStance0) * sm;
                    const f32 y = ankleY + lift * 4.0f * w * (1.0f - w);
                    const f32 pitch = (18.0f * (1.0f - sm) - 10.0f * sm) * kDegToRad;
                    return { Vec3{ footX, y, z }, pitch };
                };

                for (u32 f = 0; f < kFrames; ++f)
                {
                    const f32 u = static_cast<f32>(f) / static_cast<f32>(kFrames - 1);
                    const f32 t = u * dur;
                    times[f] = t;
                    const f32 ang = u * kTwoPi;

                    // Hips advances smoothly at constant walk speed along +Z (glTF RH forward!).
                    const Vec3 hipsW{
                        std::sin(ang) * 0.015f * S,
                        hipsY - hipDrop - hipBob * std::cos(2.0f * ang),
                        speed * t
                    };
                    hipsT[f] = toArmPos(hipsW);

                    const Quat qHipsW = Quat::fromAxisAngle({ 0, 1, 0 }, std::sin(ang) * 5.0f * kDegToRad);
                    boneR[bHips].push_back(toArmRot(qHipsW));

                    // Spine counter-twist + slight forward lean distributed across spineCount bones.
                    for (u32 k = 0; k < sc; ++k)
                    {
                        const f32 frac = 1.0f / static_cast<f32>(sc);
                        const Quat qSp = Quat::fromAxisAngle({ 1, 0, 0 }, 6.0f * frac * kDegToRad) *
                                         Quat::fromAxisAngle({ 0, 1, 0 }, -std::sin(ang) * 9.0f * frac * kDegToRad);
                        boneR[static_cast<i32>(1 + k)].push_back(toArmRot(qSp));
                    }
                    boneR[bNeck].push_back(toArmRot(Quat::fromAxisAngle({ 1, 0, 0 }, -3.0f * kDegToRad)));

                    // Arms: bring down from T-pose (or A-pose) to natural hanging sides (~72 deg below horizontal) + swing!
                    const f32 hangNeeded = (72.0f * kDegToRad) - armDrop;  // T-pose: 72 deg; A-pose: 27 deg!
                    if (sp.asymmetricLeftRaise)
                    {
                        // Left arm raised high overhead (+45 deg above horizontal), right arm stays down by side!
                        const Quat qL = Quat::fromAxisAngle({ 0, 0, 1 }, (45.0f * kDegToRad) + armDrop);
                        const Quat qR = Quat::fromAxisAngle({ 0, 0, 1 }, hangNeeded);
                        boneR[armL[1]].push_back(toArmRot(qL));
                        boneR[armL[2]].push_back(toArmRot(Quat::identity()));
                        boneR[armR[1]].push_back(toArmRot(qR));
                        boneR[armR[2]].push_back(toArmRot(Quat::identity()));
                    }
                    else if (sp.twoHandCarry)
                    {
                        // Both arms reach forward to hold an object of fixed width in front of the chest.
                        const Quat qL = Quat::fromAxisAngle({ 0, 1, 0 }, -55.0f * kDegToRad) * Quat::fromAxisAngle({ 0, 0, 1 }, -hangNeeded * 0.65f);
                        const Quat qR = Quat::fromAxisAngle({ 0, 1, 0 },  55.0f * kDegToRad) * Quat::fromAxisAngle({ 0, 0, 1 },  hangNeeded * 0.65f);
                        const Quat qFL = Quat::fromAxisAngle({ 0, 1, 0 }, -35.0f * kDegToRad);
                        const Quat qFR = Quat::fromAxisAngle({ 0, 1, 0 },  35.0f * kDegToRad);
                        boneR[armL[1]].push_back(toArmRot(qL));
                        boneR[armL[2]].push_back(toArmRot(qFL));
                        boneR[armR[1]].push_back(toArmRot(qR));
                        boneR[armR[2]].push_back(toArmRot(qFR));
                    }
                    else
                    {
                        const f32 swingL =  std::cos(ang) * 22.0f * kDegToRad;  // opposite Left leg
                        const f32 swingR = -std::cos(ang) * 22.0f * kDegToRad;
                        // In glTF RH: Left arm is at +X -> rotating around +Z by -hangNeeded brings it DOWN (-Y).
                        // Right arm is at -X -> rotating around +Z by +hangNeeded brings it DOWN (-Y).
                        const Quat qL = Quat::fromAxisAngle({ 1, 0, 0 }, swingL) * Quat::fromAxisAngle({ 0, 0, 1 }, -hangNeeded);
                        const Quat qR = Quat::fromAxisAngle({ 1, 0, 0 }, swingR) * Quat::fromAxisAngle({ 0, 0, 1 },  hangNeeded);
                        const Quat qEL = Quat::fromAxisAngle({ 1, 0, 0 }, -(20.0f + 12.0f * (std::max)(0.0f, -std::cos(ang))) * kDegToRad);
                        const Quat qER = Quat::fromAxisAngle({ 1, 0, 0 }, -(20.0f + 12.0f * (std::max)(0.0f,  std::cos(ang))) * kDegToRad);
                        boneR[armL[1]].push_back(toArmRot(qL));
                        boneR[armL[2]].push_back(toArmRot(qEL));
                        boneR[armR[1]].push_back(toArmRot(qR));
                        boneR[armR[2]].push_back(toArmRot(qER));
                    }

                    // Legs via exact analytical 2-bone IK -> planted feet in source!
                    const Vec3 hipJointL = hipsW + qHipsW.rotate(bones[legL[0]].worldPos - bones[bHips].worldPos);
                    const Vec3 hipJointR = hipsW + qHipsW.rotate(bones[legR[0]].worldPos - bones[bHips].worldPos);
                    const auto [footLW, pitchL] = footWorldAt(t, 0.0f, bones[legL[2]].worldPos.x);
                    const auto [footRW, pitchR] = footWorldAt(t, 0.5f, bones[legR[2]].worldPos.x);

                    Quat qThL, qShL, qThR, qShR;
                    solveRhLegIk(hipJointL, lenA, lenB, footLW, restThighDirL, restShinDirL, qThL, qShL);
                    solveRhLegIk(hipJointR, lenA, lenB, footRW, restThighDirR, restShinDirR, qThR, qShR);

                    const Quat localThL = (qHipsW.conjugate() * qThL).normalized();
                    const Quat localThR = (qHipsW.conjugate() * qThR).normalized();
                    const Quat worldShL = (qThL * qShL).normalized();
                    const Quat worldShR = (qThR * qShR).normalized();
                    const Quat localFtL = (worldShL.conjugate() * Quat::fromAxisAngle({ 1, 0, 0 }, pitchL)).normalized();
                    const Quat localFtR = (worldShR.conjugate() * Quat::fromAxisAngle({ 1, 0, 0 }, pitchR)).normalized();

                    boneR[legL[0]].push_back(toArmRot(localThL));
                    boneR[legL[1]].push_back(toArmRot(qShL));
                    boneR[legL[2]].push_back(toArmRot(localFtL));
                    boneR[legR[0]].push_back(toArmRot(localThR));
                    boneR[legR[1]].push_back(toArmRot(qShR));
                    boneR[legR[2]].push_back(toArmRot(localFtR));
                }

                // Pack animation samplers & channels (supports LINEAR, STEP, CUBICSPLINE).
                const u32 timeAcc = pack.pushFloats(times, "SCALAR", 1);
                JsonValue::Array samplersArr, channelsArr;
                const bool cubic = (sp.interpMode == "CUBICSPLINE");

                auto addVec3Channel = [&](u32 nodeIdx, const char* path, const std::vector<Vec3>& vals) {
                    std::vector<f32> flat;
                    flat.reserve(vals.size() * (cubic ? 9 : 3));
                    for (usize k = 0; k < vals.size(); ++k)
                    {
                        Vec3 tang{};
                        if (cubic && vals.size() >= 2)
                        {
                            const usize k0 = k > 0 ? k - 1 : 0;
                            const usize k1 = k + 1 < vals.size() ? k + 1 : vals.size() - 1;
                            const f32 span = (std::max)(times[k1] - times[k0], 1e-5f);
                            tang = (vals[k1] - vals[k0]) / span;
                        }
                        if (cubic) { flat.insert(flat.end(), { tang.x, tang.y, tang.z }); }
                        flat.insert(flat.end(), { vals[k].x, vals[k].y, vals[k].z });
                        if (cubic) { flat.insert(flat.end(), { tang.x, tang.y, tang.z }); }
                    }
                    const u32 outAcc = pack.pushFloats(flat, "VEC3", 3);
                    const u32 sampIdx = static_cast<u32>(samplersArr.size());
                    JsonValue::Object sm;
                    sm["input"] = static_cast<i32>(timeAcc);
                    sm["output"] = static_cast<i32>(outAcc);
                    sm["interpolation"] = sp.interpMode;
                    samplersArr.emplace_back(std::move(sm));
                    JsonValue::Object ch, tgt;
                    tgt["node"] = static_cast<i32>(nodeIdx);
                    tgt["path"] = path;
                    ch["sampler"] = static_cast<i32>(sampIdx);
                    ch["target"] = std::move(tgt);
                    channelsArr.emplace_back(std::move(ch));
                };

                auto addQuatChannel = [&](u32 nodeIdx, const std::vector<Quat>& vals) {
                    std::vector<f32> flat;
                    flat.reserve(vals.size() * (cubic ? 12 : 4));
                    for (usize k = 0; k < vals.size(); ++k)
                    {
                        if (cubic) { flat.insert(flat.end(), { 0, 0, 0, 0 }); }
                        flat.insert(flat.end(), { vals[k].x, vals[k].y, vals[k].z, vals[k].w });
                        if (cubic) { flat.insert(flat.end(), { 0, 0, 0, 0 }); }
                    }
                    const u32 outAcc = pack.pushFloats(flat, "VEC4", 4);
                    const u32 sampIdx = static_cast<u32>(samplersArr.size());
                    JsonValue::Object sm;
                    sm["input"] = static_cast<i32>(timeAcc);
                    sm["output"] = static_cast<i32>(outAcc);
                    sm["interpolation"] = sp.interpMode;
                    samplersArr.emplace_back(std::move(sm));
                    JsonValue::Object ch, tgt;
                    tgt["node"] = static_cast<i32>(nodeIdx);
                    tgt["path"] = "rotation";
                    ch["sampler"] = static_cast<i32>(sampIdx);
                    ch["target"] = std::move(tgt);
                    channelsArr.emplace_back(std::move(ch));
                };

                addVec3Channel(boneToNode[0], "translation", hipsT);
                for (const auto& [bIdx, quats] : boneR)
                    addQuatChannel(boneToNode[static_cast<usize>(bIdx)], quats);

                JsonValue::Object animObj;
                animObj["name"]     = sp.clipName;
                animObj["samplers"] = std::move(samplersArr);
                animObj["channels"] = std::move(channelsArr);
                animsArr.emplace_back(std::move(animObj));
            }

            JsonValue::Object root;
            JsonValue::Object asset;
            asset["version"] = "2.0";
            root["asset"] = std::move(asset);

            JsonValue::Array buffersArr;
            JsonValue::Object bufObj;
            bufObj["byteLength"] = static_cast<i32>(pack.bytes.size());
            bufObj["uri"] = "data:application/octet-stream;base64," + base64Encode(pack.bytes);
            buffersArr.emplace_back(std::move(bufObj));
            root["buffers"]     = std::move(buffersArr);
            root["bufferViews"] = std::move(pack.bufferViews);
            root["accessors"]   = std::move(pack.accessors);
            root["nodes"]       = std::move(nodesArr);
            if (!skinsArr.empty()) root["skins"] = std::move(skinsArr);
            root["animations"]  = std::move(animsArr);

            JsonValue::Array scenesArr;
            JsonValue::Object scObj;
            scObj["nodes"] = std::move(rootNodes);
            scenesArr.emplace_back(std::move(scObj));
            root["scenes"] = std::move(scenesArr);
            root["scene"]  = 0;
            return json::write(JsonValue(std::move(root)), false);
        }

        bool writeTextFile(const std::filesystem::path& p, const std::string& text)
        {
            std::error_code ec;
            if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            return out.good();
        }
    }

    bool writeDemoRetargetSourceGltf(const std::string& gltfPath)
    {
        SyntheticGltfSpec sp{};
        sp.naming          = SyntheticGltfSpec::Naming::Mixamo;
        sp.heightScale     = 1.5f;   // 1.5x taller than Hero
        sp.tPose           = true;   // T-pose source -> A-pose Hero
        sp.spineCount      = 2;      // 2 spines -> Hero's 3 spines
        sp.zUpParent       = true;   // Z-up parent armature
        sp.parentScale     = 0.01f;  // cm -> m scale on parent node
        sp.insertMidHelper = true;   // intermediate helper node between Hips and Spine
        sp.includeSkin     = true;
        sp.walkDuration    = 1.2f;
        sp.walkStrideFactor = 1.15f;
        sp.clipName        = "MixamoTallWalk";
        return writeTextFile(gltfPath, buildSyntheticGltfJson({ sp }));
    }

    // =================================================================================
    // T22.5 Self-Test Suite
    // =================================================================================
    std::string checkImportAndRetarget(AssetDatabase& assets)
    {
        namespace fs = std::filesystem;
        const fs::path tmpDir = fs::temp_directory_path() / "acheron_t22_5_selftest";
        std::error_code ec;
        fs::remove_all(tmpDir, ec);
        fs::create_directories(tmpDir, ec);

        struct Cleanup { fs::path dir; ~Cleanup() { std::error_code e; fs::remove_all(dir, e); } } cleanup{ tmpDir };

        // Ensure target skeletons exist (63-bone Creature + 12-bone Mannequin).
        const u64 creatureSkelId = AssetDatabase::idFromPath(world::kCreatureSkeleton);
        if (!assets.skeleton(creatureSkelId)) (void)world::loadBuiltinCreature(assets, creatureSkelId);
        const SkeletonAsset* creatureSkel = assets.skeleton(creatureSkelId);
        if (!creatureSkel) return "missing creature skeleton";

        const u64 manSkelId = AssetDatabase::idFromPath("builtin://skeleton/mannequin");
        if (!assets.skeleton(manSkelId)) (void)registerBuiltinCharacter(assets);
        const SkeletonAsset* manSkel = assets.skeleton(manSkelId);
        if (!manSkel) return "missing mannequin skeleton";

        // ---- 1. Multi-skin + multi-clip + mesh-less + Z-up + cm scale + intermediate node + CUBICSPLINE + STEP ----
        SyntheticGltfSpec specA{};
        specA.naming          = SyntheticGltfSpec::Naming::Mixamo;
        specA.heightScale     = 2.0f;    // 2x tall -> walks at half speed of its own size on 1x target!
        specA.tPose           = true;    // T-pose
        specA.spineCount      = 2;       // 2 spine bones (vs Creature's 3)
        specA.zUpParent       = true;    // Z-up parent node
        specA.parentScale     = 0.01f;   // cm scale in parent node
        specA.insertMidHelper = true;    // intermediate non-joint node between Hips and Spine
        specA.includeSkin     = true;
        specA.walkDuration    = 1.2f;
        specA.walkStrideFactor = 1.15f;
        specA.clipName        = "MixamoTall2xWalk";
        specA.interpMode      = "CUBICSPLINE";

        SyntheticGltfSpec specB{};
        specB.naming          = SyntheticGltfSpec::Naming::Unnamed;  // Pure unnamed bones -> tests shape/symmetry suggester!
        specB.heightScale     = 0.85f;
        specB.thighRatio      = 0.43f;   // long shins (opposite proportion vs specA and Creature!)
        specB.hipWidthScale   = 0.80f;
        specB.tPose           = false;   // A-pose
        specB.spineCount      = 4;       // 4 spine bones (vs Creature's 3 and Mannequin's 2)
        specB.zUpParent       = false;   // Y-up
        specB.parentScale     = 1.0f;
        specB.insertMidHelper = false;
        specB.includeSkin     = true;
        specB.walkDuration    = 1.0f;
        specB.walkStrideFactor = 1.12f;
        specB.clipName        = "UnnamedShortAWalk";
        specB.interpMode      = "LINEAR";

        const fs::path multiGltf = tmpDir / "multi_skeleton_walk.gltf";
        if (!writeTextFile(multiGltf, buildSyntheticGltfJson({ specA, specB })))
            return "failed to write multi_skeleton_walk.gltf";

        const fs::path animOutDir = tmpDir / "anims";
        const ImportedScene imp = assets.importGltf(multiGltf.string(), animOutDir.string());
        if (!imp.ok) return "multi-skin glTF import failed: " + imp.error;
        if (imp.skeletons.size() != 2 || imp.animClips.size() != 2)
            return std::format("expected 2 skins and 2 clips, got {} skins and {} clips", imp.skeletons.size(), imp.animClips.size());
        if (imp.savedAnimPaths.size() != 2)
            return "import did not write .achanim files to disk";

        // Verify non-overwriting .achanim export when re-importing into the same directory!
        const fs::path dupGltf = tmpDir / "multi_skeleton_walk_dup.gltf";
        if (!writeTextFile(dupGltf, buildSyntheticGltfJson({ specA }))) return "failed to write dup gltf";
        const ImportedScene impDup = assets.importGltf(dupGltf.string(), animOutDir.string());
        if (!impDup.ok || impDup.savedAnimPaths.size() != 1) return "dup import failed";
        if (impDup.savedAnimPaths[0] == imp.savedAnimPaths[0])
            return "re-import overwrote existing .achanim file instead of picking a unique name";

        // Test mesh-less & skin-less clip-only glTF with STEP interpolation!
        SyntheticGltfSpec specStep{};
        specStep.naming      = SyntheticGltfSpec::Naming::Numbered;
        specStep.heightScale = 1.1f;
        specStep.tPose       = false;
        specStep.spineCount  = 3;
        specStep.zUpParent   = false;
        specStep.parentScale = 1.0f;
        specStep.includeSkin = false;  // NO skins array and NO meshes array!
        specStep.clipName    = "NumberedStepWalk";
        specStep.interpMode  = "STEP";
        const fs::path stepGltf = tmpDir / "skinless_step.gltf";
        if (!writeTextFile(stepGltf, buildSyntheticGltfJson({ specStep }))) return "failed to write skinless_step.gltf";
        const ImportedScene impStep = assets.importGltf(stepGltf.string());
        if (!impStep.ok || impStep.skeletons.empty() || impStep.animClips.empty())
            return "skin-less / mesh-less STEP glTF failed to import: " + impStep.error;

        const SkeletonAsset* skelA = assets.skeleton(imp.skeletons[0]);
        const SkeletonAsset* skelB = assets.skeleton(imp.skeletons[1]);
        const AnimClipAsset* clipA = assets.animClip(imp.animClips[0]);
        const AnimClipAsset* clipB = assets.animClip(imp.animClips[1]);
        if (!skelA || !skelB || !clipA || !clipB) return "imported skeletons/clips missing from AssetDatabase";
        if (!clipA->compressed.valid || clipA->compressed.maxErrorMeters > 0.0025f)
            return std::format("imported clip A not compressed within bound ({:.4f} m)", clipA->compressed.maxErrorMeters);

        // ---- 2. Bone map auto-suggestion (Names + Shape) & .achbonemap JSON round-trip ----
        const BoneMap mapA        = suggestBoneMap(*skelA);
        const BoneMap mapB        = suggestBoneMap(*skelB);  // unnamed bones!
        const BoneMap mapCreature = suggestBoneMap(*creatureSkel);
        const BoneMap mapMan      = suggestBoneMap(*manSkel);

        if (!mapA.missingCore.empty())
            return std::format("Mixamo bone map missed {} core bones", mapA.missingCore.size());
        if (!mapB.missingCore.empty())
            return std::format("Unnamed-bone shape suggester missed {} core bones", mapB.missingCore.size());
        if (!mapCreature.missingCore.empty())
            return std::format("Creature bone map missed {} core bones", mapCreature.missingCore.size());
        if (!mapMan.missingCore.empty())
            return std::format("Mannequin bone map missed {} core bones", mapMan.missingCore.size());

        // Also check Rigify & VRM naming recognition.
        {
            SyntheticGltfSpec spRig = specStep; spRig.naming = SyntheticGltfSpec::Naming::Rigify; spRig.includeSkin = true;
            SyntheticGltfSpec spVrm = specStep; spVrm.naming = SyntheticGltfSpec::Naming::Vrm;    spVrm.includeSkin = true;
            const fs::path styleGltf = tmpDir / "rigify_vrm.gltf";
            if (!writeTextFile(styleGltf, buildSyntheticGltfJson({ spRig, spVrm }))) return "failed to write rigify_vrm.gltf";
            const ImportedScene impStyle = assets.importGltf(styleGltf.string());
            if (!impStyle.ok || impStyle.skeletons.size() != 2) return "rigify/vrm import failed";
            const BoneMap mRig = suggestBoneMap(*assets.skeleton(impStyle.skeletons[0]));
            const BoneMap mVrm = suggestBoneMap(*assets.skeleton(impStyle.skeletons[1]));
            if (!mRig.missingCore.empty() || !mVrm.missingCore.empty())
                return "Rigify or VRM auto-suggestion missed core bones";
        }

        // .achbonemap JSON save/load round-trip.
        const fs::path mapFile = tmpDir / "test_mixamo.achbonemap";
        if (!mapA.saveFile(mapFile.string())) return "failed to save .achbonemap";
        BoneMap mapLoaded{};
        std::string mapErr;
        if (!BoneMap::loadFile(mapFile.string(), mapLoaded, &mapErr))
            return "failed to load .achbonemap: " + mapErr;
        mapLoaded.resolveIndices(*skelA);
        if (mapLoaded.mappedCount() != mapA.mappedCount())
            return std::format(".achbonemap round-trip mapped count {} != {}", mapLoaded.mappedCount(), mapA.mappedCount());

        // Check if src == dst (identical rest pose) and log details if self-retarget fails.
        f32 selfMaxErrMm = 0.0f;
        {
            auto measureMaxErr = [&](bool useFootIk, std::string& outBone, u32& outSample) -> f32 {
                AnimClipAsset selfOut{};
                RetargetOptions selfOpt{};
                selfOpt.footIk = useFootIk;
                selfOpt.compressOutput = false;
                RetargetReport selfRep{};
                if (!retargetClip(*skelA, mapA, *clipA, *skelA, mapA, selfOpt, selfOut, &selfRep) || !selfRep.ok)
                    return 9999.0f;
                f32 maxE = 0.0f;
                Pose pSrc, pDst;
                std::vector<Mat4> mSrc, mDst;
                constexpr u32 kSamples = 30;
                for (u32 k = 0; k <= kSamples; ++k)
                {
                    const f32 tm = (k == kSamples && clipA->looping) ? (clipA->duration * 0.99999f) : (clipA->duration * static_cast<f32>(k) / static_cast<f32>(kSamples));
                    sampleClipFast(*skelA, *clipA, tm, pSrc);
                    sampleClipFast(*skelA, selfOut, tm, pDst);
                    computeModelMatrices(*skelA, pSrc, mSrc);
                    computeModelMatrices(*skelA, pDst, mDst);
                    for (usize b = 0; b < skelA->bones.size(); ++b)
                    {
                        const f32 errMm = (mSrc[b].getTranslation() - mDst[b].getTranslation()).length() * 1000.0f;
                        if (errMm > maxE) { maxE = errMm; outBone = skelA->bones[b].name; outSample = k; }
                    }
                }
                return maxE;
            };
            std::string bNoIk, bIk;
            u32 sNoIk = 0, sIk = 0;
            const f32 errNoIk = measureMaxErr(false, bNoIk, sNoIk);
            const f32 errIk   = measureMaxErr(true, bIk, sIk);
            selfMaxErrMm = errIk;
            if (errNoIk > 2.5f || errIk > 2.5f)
                return std::format("self-retarget max joint error: noIk={:.3f} mm ('{}' @{}), withIk={:.3f} mm ('{}' @{})",
                    errNoIk, bNoIk, sNoIk, errIk, bIk, sIk);
        }

        // ---- 4. Retarget Source A (2x tall T-pose Z-up cm Mixamo) onto Creature & Mannequin ----
        RetargetOptions opt{};
        opt.footIk = true;
        opt.lockPlantedFeet = true;
        opt.clampFeetToGround = true;
        opt.compressOutput = true;
        opt.compressionToleranceMeters = 0.002f;

        AnimClipAsset retAonCreature{}, retBonCreature{}, retAonMan{}, retBonMan{};
        RetargetReport repAC{}, repBC{}, repAM{}, repBM{};

        if (!retargetClip(*skelA, mapA, *clipA, *creatureSkel, mapCreature, opt, retAonCreature, &repAC) || !repAC.ok)
            return "retarget A -> Creature failed: " + repAC.error;
        if (!retargetClip(*skelB, mapB, *clipB, *creatureSkel, mapCreature, opt, retBonCreature, &repBC) || !repBC.ok)
            return "retarget B (unnamed A-pose) -> Creature failed: " + repBC.error;
        if (!retargetClip(*skelA, mapA, *clipA, *manSkel, mapMan, opt, retAonMan, &repAM) || !repAM.ok)
            return "retarget A -> Mannequin failed: " + repAM.error;
        if (!retargetClip(*skelB, mapB, *clipB, *manSkel, mapMan, opt, retBonMan, &repBM) || !repBM.ok)
            return "retarget B -> Mannequin failed: " + repBM.error;

        // Verify foot sliding < 1 cm/step (0.01 m/step) and ground penetration < 1 mm on Creature!
        if (repAC.afterCorrection.plantedStepCount == 0)
            return "no planted foot steps detected in source A walk";
        if (repAC.afterCorrection.maxSlideMetersPerStep >= 0.01f)
            return std::format("Mixamo->Creature foot slide max {:.4f} (mean {:.4f}) m/step >= 0.01 (before max {:.4f} mean {:.4f}, steps {}, srcFoot={}/{}, dstFoot={}/{})",
                repAC.afterCorrection.maxSlideMetersPerStep, repAC.afterCorrection.meanSlideMetersPerStep,
                repAC.beforeCorrection.maxSlideMetersPerStep, repAC.beforeCorrection.meanSlideMetersPerStep,
                repAC.afterCorrection.plantedStepCount,
                mapA.boneIndex(HumanoidBone::LeftFoot), mapA.boneIndex(HumanoidBone::RightFoot),
                mapCreature.boneIndex(HumanoidBone::LeftFoot), mapCreature.boneIndex(HumanoidBone::RightFoot));
        if (repAC.afterCorrection.maxPenetrationMeters > 0.0025f)
            return std::format("Mixamo->Creature foot penetration {:.2f} mm > 2.5 mm",
                repAC.afterCorrection.maxPenetrationMeters * 1000.0f);
        if (repBC.afterCorrection.maxSlideMetersPerStep >= 0.01f)
            return std::format("Unnamed->Creature foot slide max {:.4f} (mean {:.4f}) m/step >= 0.01 (before max {:.4f} mean {:.4f}, steps {}, srcFoot={}/{}, mixamo after {:.4f} before {:.4f})",
                repBC.afterCorrection.maxSlideMetersPerStep, repBC.afterCorrection.meanSlideMetersPerStep,
                repBC.beforeCorrection.maxSlideMetersPerStep, repBC.beforeCorrection.meanSlideMetersPerStep,
                repBC.afterCorrection.plantedStepCount,
                mapB.boneIndex(HumanoidBone::LeftFoot), mapB.boneIndex(HumanoidBone::RightFoot),
                repAC.afterCorrection.maxSlideMetersPerStep, repAC.beforeCorrection.maxSlideMetersPerStep);
        if (repAM.afterCorrection.maxSlideMetersPerStep >= 0.01f)
            return std::format("Mixamo->Mannequin foot slide max {:.4f} (mean {:.4f}) m/step >= 0.01",
                repAM.afterCorrection.maxSlideMetersPerStep, repAM.afterCorrection.meanSlideMetersPerStep);
        if (repBM.afterCorrection.maxSlideMetersPerStep >= 0.01f)
            return std::format("Unnamed->Mannequin foot slide max {:.4f} (mean {:.4f}) m/step >= 0.01",
                repBM.afterCorrection.maxSlideMetersPerStep, repBM.afterCorrection.meanSlideMetersPerStep);

        // Verify actual post-compression sampled clip also stays < 1 cm/step!
        const FootSlideMetrics sampledMetrics = measureFootSliding(*creatureSkel, mapCreature, retAonCreature);
        if (sampledMetrics.plantedStepCount > 0 && sampledMetrics.maxSlideMetersPerStep >= 0.01f)
            return std::format("post-compression sampled clip foot slide {:.4f} m/step >= 0.01 m/step",
                sampledMetrics.maxSlideMetersPerStep);

        // The same walk in place, as many clips come: planted feet keep to the ground that moves below them.
        {
            const i32 hips = mapA.boneIndex(HumanoidBone::Hips);
            AnimClipAsset still = *clipA;
            still.compressed = {};
            AnimClipAsset dense{};
            Vec3 travel{};
            {
                Pose p;
                std::vector<Mat4> m;
                const u32 n = static_cast<u32>(std::lround(clipA->duration * clipA->frameRate)) + 1u;
                Vec3 first{}, last{};
                for (u32 pass = 0; pass < 2; ++pass)
                    for (u32 f = 0; f < n; ++f)
                    {
                        const f32 u = static_cast<f32>(f) / static_cast<f32>(n - 1);
                        sampleClipFast(*skelA, *clipA, (std::min)(u, 0.99999f) * clipA->duration, p);
                        computeModelMatrices(*skelA, p, m);
                        const Vec3 h = m[static_cast<usize>(hips)].getTranslation();
                        if (pass == 0) { if (f == 0) first = h; last = h; if (f + 1 == n) travel = Vec3{ last.x - first.x, 0.0f, last.z - first.z }; continue; }
                        if (f == 0) for (usize b = 0; b < skelA->bones.size(); ++b) dense.tracks.push_back({ static_cast<i32>(b), skelA->bones[b].name, {}, {}, {} });
                        for (usize b = 0; b < skelA->bones.size(); ++b)
                        {
                            Vec3 at = p.positions[b];
                            if (static_cast<i32>(b) == hips)
                            {
                                const i32 up = skelA->bones[b].parentIndex;
                                const Vec3 back = travel * -u;
                                at += up >= 0 ? m[static_cast<usize>(up)].inverse().transformVector(back) : back;
                            }
                            dense.tracks[b].positions.push_back({ u * clipA->duration, at });
                            dense.tracks[b].rotations.push_back({ u * clipA->duration, p.rotations[b] });
                        }
                    }
            }
            dense.name = "InPlace"; dense.duration = clipA->duration; dense.frameRate = clipA->frameRate; dense.looping = true;
            AnimClipAsset out{};
            RetargetReport rep{};
            if (!retargetClip(*skelA, mapA, dense, *creatureSkel, mapCreature, opt, out, &rep)) return "in-place walk: " + rep.error;
            const f32 want = travel.length() / clipA->duration * rep.scaleRatio;
            if (rep.afterCorrection.plantedStepCount == 0 || rep.afterCorrection.maxSlideMetersPerStep >= 0.01f || std::abs(rep.groundSpeed - want) > want * 0.03f)
                return std::format("a walk in place slides {:.4f} m/step ({} steps, before {:.4f}) and wants ground at {:.3f} m/s, not {:.3f}", rep.afterCorrection.maxSlideMetersPerStep,
                    rep.afterCorrection.plantedStepCount, rep.beforeCorrection.maxSlideMetersPerStep, rep.groundSpeed, want);
            if (repAC.groundSpeed != 0.0f) return "a walk that moves itself got moving ground";

            // Both skeletons lying on their backs (z is up, as some tools have it): the same animation.
            const Quat lie = Quat::fromEulerDegrees({ 90, 0, 0 });
            const auto turned = [&](SkeletonAsset s) { for (auto& b : s.bones) if (b.parentIndex < 0) { b.restPosition = lie.rotate(b.restPosition); b.restRotation = lie * b.restRotation; } return s; };
            const auto turnedMap = [&](BoneMap m) { m.up = lie.rotate(m.up); m.facing = lie.rotate(m.facing); return m; };
            AnimClipAsset lying = dense;
            for (usize b = 0; b < skelA->bones.size(); ++b)
                if (skelA->bones[b].parentIndex < 0)
                {
                    for (auto& k : lying.tracks[b].positions) k.value = lie.rotate(k.value);
                    for (auto& k : lying.tracks[b].rotations) k.value = lie * k.value;
                }
            const SkeletonAsset srcLie = turned(*skelA), dstLie = turned(*creatureSkel);
            RetargetOptions plain = opt;
            plain.compressOutput = false;
            AnimClipAsset a{}, b{};
            RetargetReport ra{}, rb{};
            if (!retargetClip(*skelA, mapA, dense, *creatureSkel, mapCreature, plain, a, &ra) || !retargetClip(srcLie, turnedMap(mapA), lying, dstLie, turnedMap(mapCreature), plain, b, &rb)) return "z-up: " + rb.error;
            f32 apart = 0.0f, jump = 0.0f;
            Pose pa, pb;
            std::vector<Mat4> ma, mb;
            f32 before[2]{};
            const i32 dh = mapCreature.boneIndex(HumanoidBone::Hips);
            for (u32 f = 0; f < 60; ++f)
            {
                const f32 tm = a.duration * static_cast<f32>(f) / 60.0f;
                sampleClipFast(*creatureSkel, a, tm, pa);
                sampleClipFast(dstLie, b, tm, pb);
                computeModelMatrices(*creatureSkel, pa, ma);
                computeModelMatrices(dstLie, pb, mb);
                for (usize j = 0; j < ma.size(); ++j) apart = (std::max)(apart, (lie.rotate(ma[j].getTranslation()) - mb[j].getTranslation()).length());
                const f32 y = ma[static_cast<usize>(dh)].getTranslation().y;
                if (f > 1) jump = (std::max)(jump, std::abs(y - 2.0f * before[0] + before[1]));
                before[1] = before[0];
                before[0] = y;
            }
            if (apart > 1e-3f) return std::format("skeletons with another up axis move {:.4f} m differently", apart);
            if (jump > 0.004f) return std::format("the hips jump by {:.4f} m", jump);

            // A source on longer shins than its rest pose has: the target cannot reach and has to come down, without a jump.
            f32 down = 0.0f, bend = 0.0f;
            {
                AnimClipAsset tall = dense, free{}, held{};
                const f32 longer = 0.25f;
                const i32 up = skelA->bones[static_cast<usize>(hips)].parentIndex;
                {
                    Pose rest;
                    rest.setRestPose(*skelA);
                    computeModelMatrices(*skelA, rest, ma);
                }
                for (const auto& [foot, shin] : { std::pair{ HumanoidBone::LeftFoot, HumanoidBone::LeftShin }, std::pair{ HumanoidBone::RightFoot, HumanoidBone::RightShin } })
                {
                    const usize fb = static_cast<usize>(mapA.boneIndex(foot));
                    const f32 metres = (ma[fb].getTranslation() - ma[static_cast<usize>(mapA.boneIndex(shin))].getTranslation()).length();
                    for (auto& k : tall.tracks[fb].positions) k.value = k.value * (1.0f + longer / metres);  // the bones may be in centimetres
                }
                const Vec3 lift = up >= 0 ? ma[static_cast<usize>(up)].inverse().transformVector({ 0.0f, longer, 0.0f }) : Vec3{ 0.0f, longer, 0.0f };
                for (auto& k : tall.tracks[static_cast<usize>(hips)].positions) k.value += lift;
                RetargetOptions loose = plain;
                loose.footIk = false;
                RetargetReport r1{}, r2{};
                if (!retargetClip(*skelA, mapA, tall, *creatureSkel, mapCreature, loose, free, &r1) || !retargetClip(*skelA, mapA, tall, *creatureSkel, mapCreature, plain, held, &r2)) return "long shins: " + r1.error + r2.error;
                f32 was[2]{};
                for (u32 f = 0; f < 60; ++f)
                {
                    const f32 tm = held.duration * static_cast<f32>(f) / 60.0f;
                    sampleClipFast(*creatureSkel, free, tm, pa);
                    sampleClipFast(*creatureSkel, held, tm, pb);
                    const f32 d = pa.positions[static_cast<usize>(dh)].y - pb.positions[static_cast<usize>(dh)].y;
                    down = (std::max)(down, d);
                    if (f > 1) bend = (std::max)(bend, std::abs(d - 2.0f * was[0] + was[1]));
                    was[1] = was[0];
                    was[0] = d;
                }
                if (down < 0.02f || bend > 0.006f || r2.afterCorrection.maxSlideMetersPerStep >= 0.01f)
                    return std::format("legs too short: the hips come down {:.4f} m, jump by {:.4f} m, feet slide {:.4f} m", down, bend, r2.afterCorrection.maxSlideMetersPerStep);
            }
            ACH_LOG_INFO("Retarget", "in place: slide {:.2f} -> {:.2f} cm/step, ground {:.2f} m/s; other up axis {:.3f} mm apart; legs too short: hips {:.1f} cm lower, {:.2f} mm/frame bend", rep.beforeCorrection.maxSlideMetersPerStep * 100.0f,
                rep.afterCorrection.maxSlideMetersPerStep * 100.0f, rep.groundSpeed, apart * 1000.0f, down * 100.0f, bend * 1000.0f);
        }

        // ---- 5. 2x tall source walks at half the speed of its own size ----
        {
            // Compare a 1x source vs exact 2x source retargeted onto Creature:
            SyntheticGltfSpec spec1x = specA;
            spec1x.heightScale = 1.0f;
            spec1x.clipName    = "Mixamo1xWalk";
            const fs::path g1x = tmpDir / "scale_1x.gltf";
            if (!writeTextFile(g1x, buildSyntheticGltfJson({ spec1x }))) return "failed to write scale_1x.gltf";
            const ImportedScene imp1x = assets.importGltf(g1x.string());
            if (!imp1x.ok || imp1x.skeletons.empty() || imp1x.animClips.empty()) return "1x import failed";

            const SkeletonAsset* s1x = assets.skeleton(imp1x.skeletons[0]);
            const BoneMap m1x = suggestBoneMap(*s1x);

            // Measure source 2x speed vs retargeted speed on 1x-sized target:
            // On its own size, 2x walks at speed V_2x = 2 * V_1x. Retargeted onto 1x skeleton, it must walk at 0.5 * V_2x!
            AnimClipAsset ret2xOn1x{};
            RetargetReport rep2x1x{};
            if (!retargetClip(*skelA, mapA, *clipA, *s1x, m1x, opt, ret2xOn1x, &rep2x1x) || !rep2x1x.ok)
                return "2x -> 1x retarget failed";

            auto clipWalkSpeed = [](const SkeletonAsset& s, const AnimClipAsset& c, i32 hipsIdx) -> f32 {
                Pose p0, p1;
                std::vector<Mat4> m0, m1;
                const f32 tEnd = c.duration * 0.999f;
                sampleClipFast(s, c, 0.0f, p0);
                sampleClipFast(s, c, tEnd, p1);
                computeModelMatrices(s, p0, m0);
                computeModelMatrices(s, p1, m1);
                const Vec3 d = m1[static_cast<usize>(hipsIdx)].getTranslation() - m0[static_cast<usize>(hipsIdx)].getTranslation();
                return std::sqrt(d.x * d.x + d.z * d.z) / (std::max)(tEnd, 1e-4f);
            };

            const f32 srcSpeed2x = clipWalkSpeed(*skelA, *clipA, mapA.boneIndex(HumanoidBone::Hips));
            const f32 dstSpeed1x = clipWalkSpeed(*s1x, ret2xOn1x, m1x.boneIndex(HumanoidBone::Hips));
            const f32 ratio = srcSpeed2x > 1e-4f ? (dstSpeed1x / srcSpeed2x) : 0.0f;
            if (std::abs(ratio - 0.5f) > 0.02f)
                return std::format("2x tall source speed ratio {:.4f} != 0.500 (src {:.3f} m/s -> dst {:.3f} m/s)",
                    ratio, srcSpeed2x, dstSpeed1x);
        }

        // ---- 6. Left stays left (asymmetric Left-arm-raised clip) ----
        {
            SyntheticGltfSpec specLeft = specA;
            specLeft.asymmetricLeftRaise = true;
            specLeft.clipName = "LeftRaise";
            const fs::path gLeft = tmpDir / "left_raise.gltf";
            if (!writeTextFile(gLeft, buildSyntheticGltfJson({ specLeft }))) return "failed to write left_raise.gltf";
            const ImportedScene impL = assets.importGltf(gLeft.string());
            if (!impL.ok || impL.skeletons.empty() || impL.animClips.empty()) return "left_raise import failed";
            const SkeletonAsset* sL = assets.skeleton(impL.skeletons[0]);
            const AnimClipAsset* cL = assets.animClip(impL.animClips[0]);
            const BoneMap mL = suggestBoneMap(*sL);

            AnimClipAsset retL{};
            RetargetReport repL{};
            if (!retargetClip(*sL, mL, *cL, *creatureSkel, mapCreature, opt, retL, &repL) || !repL.ok)
                return "left_raise retarget failed";

            Pose p;
            std::vector<Mat4> m;
            sampleClipFast(*creatureSkel, retL, retL.duration * 0.5f, p);
            computeModelMatrices(*creatureSkel, p, m);
            const i32 handL = mapCreature.boneIndex(HumanoidBone::LeftHand);
            const i32 handR = mapCreature.boneIndex(HumanoidBone::RightHand);
            const i32 head  = mapCreature.boneIndex(HumanoidBone::Head);
            if (handL < 0 || handR < 0 || head < 0) return "creature missing hand/head";
            const f32 yL = m[static_cast<usize>(handL)].getTranslation().y;
            const f32 yR = m[static_cast<usize>(handR)].getTranslation().y;
            const f32 yH = m[static_cast<usize>(head)].getTranslation().y;
            if (!(yL > yH + 0.10f && yL > yR + 0.45f))
                return std::format("left-stays-left / T-to-A alignment failed: LeftHand.y={:.3f}, RightHand.y={:.3f}, Head.y={:.3f}", yL, yR, yH);
        }

        // ---- 7. Hand-to-hand distance preservation ----
        {
            SyntheticGltfSpec specCarry = specA;
            specCarry.twoHandCarry = true;
            specCarry.clipName = "TwoHandCarry";
            const fs::path gCarry = tmpDir / "carry.gltf";
            if (!writeTextFile(gCarry, buildSyntheticGltfJson({ specCarry }))) return "failed to write carry.gltf";
            const ImportedScene impC = assets.importGltf(gCarry.string());
            if (!impC.ok || impC.skeletons.empty() || impC.animClips.empty()) return "carry import failed";
            const SkeletonAsset* sC = assets.skeleton(impC.skeletons[0]);
            const AnimClipAsset* cC = assets.animClip(impC.animClips[0]);
            const BoneMap mC = suggestBoneMap(*sC);

            RetargetOptions handOpt = opt;
            handOpt.preserveHandDistance = true;
            AnimClipAsset retC{};
            RetargetReport repC{};
            if (!retargetClip(*sC, mC, *cC, *creatureSkel, mapCreature, handOpt, retC, &repC) || !repC.ok)
                return "carry retarget failed";
            if (repC.handDistanceErrorAfter > 0.005f)
                return std::format("hand distance preservation error {:.4f} m > 5 mm", repC.handDistanceErrorAfter);
        }

        // ---- 8. Missing bones do not crash ----
        {
            BoneMap partialSrc = mapA;
            partialSrc.clearBone(HumanoidBone::LeftUpperArm);
            partialSrc.clearBone(HumanoidBone::LeftForearm);
            partialSrc.clearBone(HumanoidBone::LeftFoot);
            partialSrc.clearBone(HumanoidBone::Spine2);
            BoneMap partialDst = mapCreature;
            partialDst.clearBone(HumanoidBone::RightFoot);
            partialDst.clearBone(HumanoidBone::Head);

            AnimClipAsset partialOut{};
            RetargetReport partialRep{};
            if (!retargetClip(*skelA, partialSrc, *clipA, *creatureSkel, partialDst, opt, partialOut, &partialRep) || !partialRep.ok)
                return "retarget with missing bones failed unexpectedly";

            // Even an almost-empty skeleton (1 bone) must not crash!
            SkeletonAsset tinySkel{};
            tinySkel.name = "Tiny";
            tinySkel.bones.push_back({ "Hips", -1, { 0, 0.9f, 0 }, Quat::identity(), { 1, 1, 1 }, Mat4::translation({ 0, -0.9f, 0 }) });
            const BoneMap tinyMap = suggestBoneMap(tinySkel);
            AnimClipAsset tinyOut{};
            RetargetReport tinyRep{};
            if (!retargetClip(*skelA, mapA, *clipA, tinySkel, tinyMap, opt, tinyOut, &tinyRep) || !tinyRep.ok)
                return "1-bone target retarget failed";
        }

        // ---- 9. Damaged glTF files return an error message and nothing else ----
        {
            struct BadCase { const char* name; std::string content; };
            const BadCase cases[] = {
                { "bad_json.gltf", "{ not valid json" },
                { "no_asset.gltf", R"({"nodes":[{"name":"A"}]})" },
                { "missing_buf.gltf", R"({"asset":{"version":"2.0"},"buffers":[{"uri":"does_not_exist.bin","byteLength":16}]})" },
                { "oob_bv.gltf", R"({"asset":{"version":"2.0"},"buffers":[{"uri":"data:application/octet-stream;base64,AAAA","byteLength":3}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":999}],"accessors":[{"bufferView":0,"componentType":5126,"count":10,"type":"VEC3"}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]})" },
                { "oob_joint.gltf", R"({"asset":{"version":"2.0"},"nodes":[{"name":"A"}],"skins":[{"joints":[0,99]}]})" },
                { "node_cycle.gltf", R"({"asset":{"version":"2.0"},"nodes":[{"name":"A","children":[1]},{"name":"B","children":[0]}]})" },
                { "oob_sampler.gltf", R"({"asset":{"version":"2.0"},"nodes":[{"name":"A"}],"animations":[{"samplers":[],"channels":[{"sampler":5,"target":{"node":0,"path":"translation"}}]}]})" },
                { "trunc_glb.glb", std::string("glTF\x02\x00\x00\x00\xFF\x00\x00\x00", 12) }
            };
            for (const BadCase& bc : cases)
            {
                const fs::path bp = tmpDir / bc.name;
                if (!writeTextFile(bp, bc.content)) return std::format("failed to write {}", bc.name);
                const ImportedScene bad = assets.importGltf(bp.string());
                if (bad.ok || bad.error.empty())
                    return std::format("damaged glTF '{}' unexpectedly succeeded or had empty error", bc.name);
            }
        }

        ACH_LOG_INFO("SelfTest",
            "T22.5 Import & Retarget: selfMaxErr={:.3f} mm, Mixamo->Creature slide {:.2f}->{:.2f} cm/step (pen {:.2f}->{:.2f} mm), Unnamed->Creature slide {:.2f}->{:.2f} cm/step (pen {:.2f}->{:.2f} mm), Mixamo->Mannequin slide {:.2f}->{:.2f} cm/step (pen {:.2f}->{:.2f} mm), compressed {:.1f}x ({:.3f} mm)",
            selfMaxErrMm,
            repAC.beforeCorrection.meanSlideMetersPerStep * 100.0f, repAC.afterCorrection.meanSlideMetersPerStep * 100.0f,
            repAC.beforeCorrection.maxPenetrationMeters * 1000.0f, repAC.afterCorrection.maxPenetrationMeters * 1000.0f,
            repBC.beforeCorrection.meanSlideMetersPerStep * 100.0f, repBC.afterCorrection.meanSlideMetersPerStep * 100.0f,
            repBC.beforeCorrection.maxPenetrationMeters * 1000.0f, repBC.afterCorrection.maxPenetrationMeters * 1000.0f,
            repAM.beforeCorrection.meanSlideMetersPerStep * 100.0f, repAM.afterCorrection.meanSlideMetersPerStep * 100.0f,
            repAM.beforeCorrection.maxPenetrationMeters * 1000.0f, repAM.afterCorrection.maxPenetrationMeters * 1000.0f,
            repAC.compression.ratio, repAC.compression.maxErrorMeters * 1000.0f);

        return {};
    }
}

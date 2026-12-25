// =====================================================================================
// glTF 2.0 importer (.gltf + external/embedded buffers, and binary .glb), from scratch.
// Converts glTF's right-handed space to Acheron's left-handed space by mirroring Z.
// T22.5: full skins/animations import (STEP/LINEAR/CUBICSPLINE, multiple skins & clips,
// mesh-less clips, intermediate/parent node hierarchies, non-unit scale & up-axis
// folding, resampling, error-bounded compression, non-overwriting .achanim output,
// and strict bounds validation on every index, count, and offset).
// =====================================================================================
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Content/AssetCooker.h>
#include <Acheron/World/TreeGenerator.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace acheron::content
{
    namespace fs = std::filesystem;

    namespace
    {
        std::optional<std::vector<u8>> readAll(const fs::path& p)
        {
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) return std::nullopt;
            const auto pos = f.tellg();
            if (pos < 0) return std::nullopt;
            const auto size = static_cast<usize>(pos);
            std::vector<u8> d(size);
            f.seekg(0);
            if (size && !f.read(reinterpret_cast<char*>(d.data()), static_cast<std::streamsize>(size))) return std::nullopt;
            return d;
        }

        std::vector<u8> base64Decode(std::string_view in)
        {
            auto val = [](char c) -> int {
                if (c >= 'A' && c <= 'Z') return c - 'A';
                if (c >= 'a' && c <= 'z') return c - 'a' + 26;
                if (c >= '0' && c <= '9') return c - '0' + 52;
                if (c == '+' || c == '-') return 62;
                if (c == '/' || c == '_') return 63;
                return -1;
            };
            std::vector<u8> out;
            out.reserve(in.size() * 3 / 4);
            u32 buf = 0;
            int bits = 0;
            for (char c : in)
            {
                if (c == '=') break;
                const int v = val(c);
                if (v < 0) continue;
                buf = (buf << 6) | static_cast<u32>(v);
                bits += 6;
                if (bits >= 8)
                {
                    bits -= 8;
                    out.push_back(static_cast<u8>((buf >> bits) & 0xFF));
                }
            }
            return out;
        }

        std::string urlDecode(const std::string& s)
        {
            std::string out;
            for (usize i = 0; i < s.size(); ++i)
            {
                if (s[i] == '%' && i + 2 < s.size())
                {
                    out.push_back(static_cast<char>(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)));
                    i += 2;
                }
                else
                {
                    out.push_back(s[i]);
                }
            }
            return out;
        }

        bool validComponentType(u32 t) noexcept
        {
            return t == 5120 || t == 5121 || t == 5122 || t == 5123 || t == 5125 || t == 5126;
        }

        u32 componentSize(u32 t) noexcept
        {
            return (t == 5120 || t == 5121) ? 1 : ((t == 5122 || t == 5123) ? 2 : 4);
        }

        u32 componentCount(const std::string& type) noexcept
        {
            if (type == "SCALAR") return 1;
            if (type == "VEC2") return 2;
            if (type == "VEC3") return 3;
            if (type == "VEC4") return 4;
            if (type == "MAT4") return 16;
            return 0;
        }

        bool jsonNonNegInt(const JsonValue& v, u64& out) noexcept
        {
            if (!v.isNumber()) return false;
            const f64 n = v.asNumber();
            if (!std::isfinite(n) || n < 0.0 || n > 4294967295.0) return false;
            out = static_cast<u64>(n);
            return true;
        }

        bool jsonIndex(const JsonValue& v, usize limit, u32& out) noexcept
        {
            u64 raw = 0;
            if (!jsonNonNegInt(v, raw) || raw >= limit) return false;
            out = static_cast<u32>(raw);
            return true;
        }

        struct Accessor
        {
            const u8* data{ nullptr };
            u32 count{ 0 };
            u32 components{ 1 };
            u32 componentType{ 5126 };
            u32 stride{ 0 };
            bool normalized{ false };

            [[nodiscard]] f32 get(u32 i, u32 c) const noexcept
            {
                if (!data || i >= count || c >= components) return 0.0f;
                const u8* p = data + static_cast<usize>(i) * stride;
                switch (componentType)
                {
                    case 5126: { f32 v; std::memcpy(&v, p + c * 4, 4); return std::isfinite(v) ? v : 0.0f; }
                    case 5121: { const f32 v = p[c]; return normalized ? v / 255.0f : v; }
                    case 5120: { const f32 v = static_cast<i8>(p[c]); return normalized ? (std::max)(v / 127.0f, -1.0f) : v; }
                    case 5123: { u16 v; std::memcpy(&v, p + c * 2, 2); return normalized ? v / 65535.0f : static_cast<f32>(v); }
                    case 5122: { i16 v; std::memcpy(&v, p + c * 2, 2); return normalized ? (std::max)(v / 32767.0f, -1.0f) : static_cast<f32>(v); }
                    case 5125: { u32 v; std::memcpy(&v, p + c * 4, 4); return static_cast<f32>(v); }
                    default: return 0.0f;
                }
            }
            [[nodiscard]] u32 getIndex(u32 i) const noexcept
            {
                if (!data || i >= count) return 0u;
                const u8* p = data + static_cast<usize>(i) * stride;
                switch (componentType)
                {
                    case 5121: return p[0];
                    case 5123: { u16 v; std::memcpy(&v, p, 2); return v; }
                    case 5125: { u32 v; std::memcpy(&v, p, 4); return v; }
                    default: return 0u;
                }
            }
        };

        // Mirror Z: glTF (right-handed) -> Acheron (left-handed).
        Vec3 flip(const Vec3& v) noexcept { return { v.x, v.y, -v.z }; }
        Quat flip(const Quat& q) noexcept { return Quat{ -q.x, -q.y, q.z, q.w }; }

        bool finiteVec3(const Vec3& v) noexcept
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool finiteQuat(const Quat& q) noexcept
        {
            return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
        }

        // Safe TRS decomposition for row-major DirectXMath matrices (handles reflections & near-zero scale).
        void decomposeMat4(const Mat4& m, Vec3& outT, Quat& outR, Vec3& outS) noexcept
        {
            DirectX::XMVECTOR vs, vr, vt;
            if (DirectX::XMMatrixDecompose(&vs, &vr, &vt, m.toXM()))
            {
                outT = Vec3(vt);
                outR = Quat(vr).normalized();
                outS = Vec3(vs);
                if (finiteVec3(outT) && finiteQuat(outR) && finiteVec3(outS)) return;
            }
            outT = m.getTranslation();
            Vec3 r0{ m.m._11, m.m._12, m.m._13 };
            Vec3 r1{ m.m._21, m.m._22, m.m._23 };
            Vec3 r2{ m.m._31, m.m._32, m.m._33 };
            f32 sx = r0.length(), sy = r1.length(), sz = r2.length();
            if (sx > 1e-7f) r0 = r0 / sx; else { r0 = { 1, 0, 0 }; sx = 0.0f; }
            if (sy > 1e-7f) r1 = r1 / sy; else { r1 = { 0, 1, 0 }; sy = 0.0f; }
            if (sz > 1e-7f) r2 = r2 / sz; else { r2 = { 0, 0, 1 }; sz = 0.0f; }
            const f32 det = Vec3::dot(r0, Vec3::cross(r1, r2));
            if (det < 0.0f) { sx = -sx; r0 = -r0; }
            outS = { sx, sy, sz };
            DirectX::XMFLOAT4X4 rm{};
            rm._11 = r0.x; rm._12 = r0.y; rm._13 = r0.z; rm._14 = 0.0f;
            rm._21 = r1.x; rm._22 = r1.y; rm._23 = r1.z; rm._24 = 0.0f;
            rm._31 = r2.x; rm._32 = r2.y; rm._33 = r2.z; rm._34 = 0.0f;
            rm._41 = 0.0f; rm._42 = 0.0f; rm._43 = 0.0f; rm._44 = 1.0f;
            outR = Quat(DirectX::XMQuaternionRotationMatrix(DirectX::XMLoadFloat4x4(&rm))).normalized();
            if (!finiteQuat(outR)) outR = Quat::identity();
            if (!finiteVec3(outT)) outT = {};
            if (!finiteVec3(outS)) outS = { 1, 1, 1 };
        }

        enum class GltfInterp : u8 { Linear = 0, Step = 1, CubicSpline = 2 };

        struct RawChannel
        {
            u32 targetNode{ 0 };
            std::string path;  // "translation", "rotation", "scale", "weights"
            GltfInterp interp{ GltfInterp::Linear };
            std::vector<f32> times;
            std::vector<f32> values;  // tightly packed (3 for T/S, 4 for R, N for weights; x3 for CubicSpline)
            u32 strideFloats{ 1 };    // floats per sample value (3, 4, or morph target count)
        };

        // Evaluates a glTF channel at time `t` (in glTF space, before Z-flip).
        void evalRawChannel(const RawChannel& ch, f32 t, f32* outVals) noexcept
        {
            const usize n = ch.times.size();
            const u32 d = ch.strideFloats;
            if (n == 0 || d == 0) return;

            auto copyVal = [&](usize keyIdx) {
                const usize base = (ch.interp == GltfInterp::CubicSpline) ? (keyIdx * 3 + 1) * d : keyIdx * d;
                for (u32 c = 0; c < d; ++c) outVals[c] = ch.values[base + c];
            };

            if (n == 1 || t <= ch.times.front()) { copyVal(0); return; }
            if (t >= ch.times.back()) { copyVal(n - 1); return; }

            // Binary search for interval [lo, lo + 1] containing t.
            usize lo = 0, hi = n - 1;
            while (lo + 1 < hi)
            {
                const usize mid = (lo + hi) >> 1;
                if (ch.times[mid] <= t) lo = mid;
                else hi = mid;
            }
            const f32 t0 = ch.times[lo];
            const f32 t1 = ch.times[lo + 1];
            const f32 dt = t1 - t0;

            if (ch.interp == GltfInterp::Step || dt <= 1e-7f)
            {
                copyVal(lo);
                return;
            }

            const f32 s = std::clamp((t - t0) / dt, 0.0f, 1.0f);
            if (ch.interp == GltfInterp::Linear)
            {
                const f32* v0 = ch.values.data() + lo * d;
                const f32* v1 = ch.values.data() + (lo + 1) * d;
                if (ch.path == "rotation" && d == 4)
                {
                    const Quat q0 = Quat{ v0[0], v0[1], v0[2], v0[3] }.normalized();
                    const Quat q1 = Quat{ v1[0], v1[1], v1[2], v1[3] }.normalized();
                    const Quat q  = Quat::slerp(q0, q1, s);
                    outVals[0] = q.x; outVals[1] = q.y; outVals[2] = q.z; outVals[3] = q.w;
                }
                else
                {
                    for (u32 c = 0; c < d; ++c) outVals[c] = v0[c] + (v1[c] - v0[c]) * s;
                }
                return;
            }

            // CUBICSPLINE (glTF 2.0 spec Appendix C)
            const f32 s2 = s * s, s3 = s2 * s;
            const f32 h00 = 2.0f * s3 - 3.0f * s2 + 1.0f;
            const f32 h10 = (s3 - 2.0f * s2 + s) * dt;
            const f32 h01 = -2.0f * s3 + 3.0f * s2;
            const f32 h11 = (s3 - s2) * dt;
            const f32* vk   = ch.values.data() + (lo * 3 + 1) * d;
            const f32* bk   = ch.values.data() + (lo * 3 + 2) * d;
            const f32* ak1  = ch.values.data() + ((lo + 1) * 3 + 0) * d;
            const f32* vk1  = ch.values.data() + ((lo + 1) * 3 + 1) * d;
            for (u32 c = 0; c < d; ++c)
                outVals[c] = h00 * vk[c] + h10 * bk[c] + h01 * vk1[c] + h11 * ak1[c];
            if (ch.path == "rotation" && d == 4)
            {
                const Quat q = Quat{ outVals[0], outVals[1], outVals[2], outVals[3] }.normalized();
                outVals[0] = q.x; outVals[1] = q.y; outVals[2] = q.z; outVals[3] = q.w;
            }
        }

        f32 inferFrameRate(const std::vector<RawChannel>& channels)
        {
            std::vector<f32> dts;
            for (const RawChannel& ch : channels)
            {
                for (usize i = 1; i < ch.times.size(); ++i)
                {
                    const f32 dt = ch.times[i] - ch.times[i - 1];
                    if (dt > 1e-4f && dt < 1.0f) dts.push_back(dt);
                }
            }
            if (dts.empty()) return 30.0f;
            std::nth_element(dts.begin(), dts.begin() + dts.size() / 2, dts.end());
            const f32 med = dts[dts.size() / 2];
            f32 fps = std::round(1.0f / (std::max)(med, 1e-4f));
            for (f32 stdRate : { 24.0f, 25.0f, 30.0f, 50.0f, 60.0f, 120.0f })
            {
                if (std::abs(fps - stdRate) <= stdRate * 0.04f) { fps = stdRate; break; }
            }
            return std::clamp(fps, 15.0f, 120.0f);
        }

        std::string sanitizeFileStem(std::string_view name)
        {
            std::string out;
            out.reserve(name.size());
            for (char c : name)
            {
                const bool bad = (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
                                  c == '"' || c == '<' || c == '>' || c == '|' || static_cast<unsigned char>(c) < 32);
                out.push_back(bad ? '_' : c);
            }
            while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
            if (out.empty()) out = "Clip";
            return out;
        }

        std::string makeUniqueAnimPath(const fs::path& dir, const std::string& clipName)
        {
            std::error_code ec;
            fs::create_directories(dir, ec);
            const std::string stem = sanitizeFileStem(clipName);
            fs::path candidate = dir / (stem + ".achanim");
            if (!fs::exists(candidate, ec)) return candidate.generic_string();
            for (u32 idx = 1; idx < 100000; ++idx)
            {
                candidate = dir / std::format("{}_{}.achanim", stem, idx);
                if (!fs::exists(candidate, ec)) return candidate.generic_string();
            }
            return (dir / std::format("{}_new.achanim", stem)).generic_string();
        }
    }

    ImportedScene AssetDatabase::importGltf(const std::string& file, const std::string& saveClipsDir)
    {
        ImportedScene out{};
        std::error_code noFile;
        const fs::path path = fs::exists(file, noFile) ? fs::path(file) : fs::path(m_contentRoot + file);  // scenes name it from the content root
        const fs::path dir = path.parent_path();
        out.name = path.stem().string();
        m_importedFiles[file] = true;

        auto bytes = readAll(path);
        if (!bytes) { out.error = "Cannot read " + file; return out; }
        if (bytes->empty()) { out.error = "Empty glTF file: " + file; return out; }

        // ---- container ----------------------------------------------------------------
        std::string jsonText;
        std::vector<u8> glbBin;
        if (bytes->size() >= 4 && std::memcmp(bytes->data(), "glTF", 4) == 0)
        {
            if (bytes->size() < 12) { out.error = "Truncated GLB header"; return out; }
            u32 version = 0, totalLen = 0;
            std::memcpy(&version, bytes->data() + 4, 4);
            std::memcpy(&totalLen, bytes->data() + 8, 4);
            if (version != 2) { out.error = std::format("Unsupported GLB version {}", version); return out; }
            if (totalLen < 12 || totalLen > bytes->size()) { out.error = "Truncated GLB container"; return out; }
            usize off = 12;
            bool gotJson = false;
            while (off + 8 <= totalLen)
            {
                u32 len = 0, type = 0;
                std::memcpy(&len, bytes->data() + off, 4);
                std::memcpy(&type, bytes->data() + off + 4, 4);
                off += 8;
                if (len > totalLen - off) { out.error = "Truncated GLB chunk"; return out; }
                if (type == 0x4E4F534A)
                {
                    jsonText.assign(reinterpret_cast<const char*>(bytes->data() + off), len);
                    gotJson = true;
                }
                else if (type == 0x004E4942)
                {
                    glbBin.assign(bytes->data() + off, bytes->data() + off + len);
                }
                const usize padded = (static_cast<usize>(len) + 3ull) & ~3ull;
                if (padded > totalLen - off) break;
                off += padded;
            }
            if (!gotJson) { out.error = "GLB missing JSON chunk"; return out; }
        }
        else
        {
            jsonText.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        }

        auto parsed = JsonValue::parse(jsonText);
        if (!parsed) { out.error = "JSON error: " + parsed.error(); return out; }
        const JsonValue& g = *parsed;
        if (!g.isObject()) { out.error = "glTF root must be a JSON object"; return out; }
        if (!g["asset"].isObject()) { out.error = "glTF missing asset header"; return out; }
        if (g["asset"].contains("version"))
        {
            const std::string ver = g["asset"]["version"].asString();
            if (!ver.empty() && ver[0] != '2') { out.error = "Unsupported glTF version: " + ver; return out; }
        }

        // ---- buffers ------------------------------------------------------------------
        std::vector<std::vector<u8>> buffers;
        if (g.contains("buffers") && !g["buffers"].isArray()) { out.error = "glTF buffers must be an array"; return out; }
        for (const JsonValue& b : g["buffers"].asArray())
        {
            if (!b.isObject()) { out.error = "Invalid glTF buffer entry"; return out; }
            const std::string uri = b["uri"].asString();
            if (uri.empty())
            {
                if (glbBin.empty() && b["byteLength"].asNumber(0) > 0) { out.error = "Missing GLB binary buffer"; return out; }
                buffers.push_back(glbBin);
                continue;
            }
            if (uri.starts_with("data:"))
            {
                const auto comma = uri.find(',');
                if (comma == std::string::npos) { out.error = "Malformed data URI in buffer"; return out; }
                buffers.push_back(base64Decode(std::string_view(uri).substr(comma + 1)));
                continue;
            }
            auto data = readAll(dir / urlDecode(uri));
            if (!data) { out.error = "Missing buffer " + uri; return out; }
            buffers.push_back(std::move(*data));
        }

        const auto& bufferViewsArr = g["bufferViews"].asArray();
        const auto& accessorsArr   = g["accessors"].asArray();
        if (g.contains("bufferViews") && !g["bufferViews"].isArray()) { out.error = "glTF bufferViews must be an array"; return out; }
        if (g.contains("accessors") && !g["accessors"].isArray()) { out.error = "glTF accessors must be an array"; return out; }

        auto bufferView = [&](u32 index, u32& byteStride, usize& length) -> const u8* {
            if (index >= bufferViewsArr.size()) return nullptr;
            const JsonValue& bv = bufferViewsArr[index];
            if (!bv.isObject()) return nullptr;
            u32 buffer = 0;
            if (!jsonIndex(bv["buffer"], buffers.size(), buffer)) return nullptr;
            u64 off64 = 0, len64 = 0, stride64 = 0;
            if (bv.contains("byteOffset") && !jsonNonNegInt(bv["byteOffset"], off64)) return nullptr;
            if (!jsonNonNegInt(bv["byteLength"], len64)) return nullptr;
            if (bv.contains("byteStride") && !jsonNonNegInt(bv["byteStride"], stride64)) return nullptr;
            const usize bufSize = buffers[buffer].size();
            if (off64 > bufSize || len64 > bufSize - off64) return nullptr;
            length     = static_cast<usize>(len64);
            byteStride = static_cast<u32>(stride64);
            return buffers[buffer].data() + static_cast<usize>(off64);
        };

        std::deque<std::vector<u8>> unpacked;  // T13.6: sparse accessors, how exporters store morph targets
        auto accessor = [&](u32 index, Accessor& acc) -> bool {
            acc = {};
            if (index >= accessorsArr.size()) return false;
            const JsonValue& a = accessorsArr[index];
            if (!a.isObject()) return false;
            u64 compType64 = 0, count64 = 0, byteOff64 = 0;
            if (!jsonNonNegInt(a["componentType"], compType64) || !validComponentType(static_cast<u32>(compType64))) return false;
            if (!jsonNonNegInt(a["count"], count64) || count64 > (1ull << 26)) return false;
            if (a.contains("byteOffset") && !jsonNonNegInt(a["byteOffset"], byteOff64)) return false;
            const u32 comps = componentCount(a["type"].asString());
            if (comps == 0) return false;

            acc.componentType = static_cast<u32>(compType64);
            acc.components    = comps;
            acc.count         = static_cast<u32>(count64);
            acc.normalized    = a["normalized"].asBool(false);
            const u32 elemSize = acc.components * componentSize(acc.componentType);

            if (const JsonValue& sp = a["sparse"]; sp.isObject())
            {
                if (!sp["indices"].isObject() || !sp["values"].isObject()) return false;
                u64 spCount64 = 0;
                if (!jsonNonNegInt(sp["count"], spCount64) || spCount64 > acc.count) return false;
                acc.stride = elemSize;
                std::vector<u8> all(static_cast<usize>(acc.count) * acc.stride);
                const auto view = [&](const JsonValue& bvVal, const JsonValue& offVal, u32 elemSz, u32 cnt, u32& step) -> const u8* {
                    u32 bvIdx = 0;
                    u64 offV = 0;
                    if (!jsonIndex(bvVal, bufferViewsArr.size(), bvIdx)) return nullptr;
                    if (!offVal.isNull() && !jsonNonNegInt(offVal, offV)) return nullptr;
                    u32 stride = 0;
                    usize len = 0;
                    const u8* p = bufferView(bvIdx, stride, len);
                    if (!p) return nullptr;
                    step = stride ? stride : elemSz;
                    if (step < elemSz) return nullptr;
                    if (cnt == 0) return p;
                    if (offV > len || elemSz > len - offV) return nullptr;
                    if (static_cast<u64>(cnt - 1) * step > len - offV - elemSz) return nullptr;
                    return p + static_cast<usize>(offV);
                };
                u32 step = 0;
                if (a.contains("bufferView"))
                {
                    const u8* p = view(a["bufferView"], a["byteOffset"], acc.stride, acc.count, step);
                    if (!p) return false;
                    for (u32 i = 0; i < acc.count; ++i)
                        std::memcpy(all.data() + static_cast<usize>(i) * acc.stride, p + static_cast<usize>(i) * step, acc.stride);
                }
                u64 idxType64 = 0;
                if (!jsonNonNegInt(sp["indices"]["componentType"], idxType64)) return false;
                if (idxType64 != 5121 && idxType64 != 5123 && idxType64 != 5125) return false;
                Accessor at{};
                at.componentType = static_cast<u32>(idxType64);
                at.components    = 1;
                at.count         = static_cast<u32>(spCount64);
                at.data          = view(sp["indices"]["bufferView"], sp["indices"]["byteOffset"], componentSize(at.componentType), at.count, at.stride);
                const u8* values = view(sp["values"]["bufferView"], sp["values"]["byteOffset"], acc.stride, at.count, step);
                if (!at.data || !values) return false;
                for (u32 k = 0; k < at.count; ++k)
                {
                    const u32 i = at.getIndex(k);
                    if (i >= acc.count) return false;
                    std::memcpy(all.data() + static_cast<usize>(i) * acc.stride, values + static_cast<usize>(k) * step, acc.stride);
                }
                acc.data = unpacked.emplace_back(std::move(all)).data();
                return true;
            }
            if (!a.contains("bufferView"))
            {
                // glTF allows an accessor without bufferView (zero-filled).
                acc.stride = elemSize;
                std::vector<u8> zeros(static_cast<usize>(acc.count) * acc.stride, 0);
                acc.data = unpacked.emplace_back(std::move(zeros)).data();
                return true;
            }
            u32 bvIdx = 0;
            if (!jsonIndex(a["bufferView"], bufferViewsArr.size(), bvIdx)) return false;
            u32 stride = 0;
            usize len = 0;
            const u8* base = bufferView(bvIdx, stride, len);
            if (!base) return false;
            acc.stride = stride ? stride : elemSize;
            if (acc.stride < elemSize) return false;
            if (acc.count == 0) { acc.data = base; return true; }
            if (byteOff64 > len || elemSize > len - byteOff64) return false;
            if (static_cast<u64>(acc.count - 1) * acc.stride > len - byteOff64 - elemSize) return false;
            acc.data = base + static_cast<usize>(byteOff64);
            return true;
        };

        // ---- node hierarchy (parsed before skins & meshes so joint remapping works) ----
        if (g.contains("nodes") && !g["nodes"].isArray()) { out.error = "glTF nodes must be an array"; return out; }
        const auto& nodes = g["nodes"].asArray();
        std::vector<bool> isChild(nodes.size(), false);
        std::vector<i32> nodeParent(nodes.size(), -1);
        out.nodes.resize(nodes.size());
        for (usize i = 0; i < nodes.size(); ++i)
        {
            const JsonValue& n = nodes[i];
            if (!n.isObject()) { out.error = std::format("Invalid glTF node {}", i); return out; }
            ImportedNode& in = out.nodes[i];
            in.name = n["name"].isString() ? n["name"].asString() : std::format("Node {}", i);

            Vec3 t{ 0, 0, 0 }, s{ 1, 1, 1 };
            Quat r = Quat::identity();
            if (n.contains("matrix"))
            {
                if (!n["matrix"].isArray() || n["matrix"].size() != 16) { out.error = std::format("Invalid matrix on node {}", i); return out; }
                Mat4 m{};
                for (int k = 0; k < 16; ++k) (&m.m._11)[k] = n["matrix"][static_cast<usize>(k)].asFloat();
                decomposeMat4(m, t, r, s);
            }
            else
            {
                if (n["translation"].isArray() && n["translation"].size() >= 3)
                    t = { n["translation"][0].asFloat(), n["translation"][1].asFloat(), n["translation"][2].asFloat() };
                if (n["rotation"].isArray() && n["rotation"].size() >= 4)
                    r = Quat{ n["rotation"][0].asFloat(), n["rotation"][1].asFloat(), n["rotation"][2].asFloat(), n["rotation"][3].asFloat(1) };
                if (n["scale"].isArray() && n["scale"].size() >= 3)
                    s = { n["scale"][0].asFloat(1), n["scale"][1].asFloat(1), n["scale"][2].asFloat(1) };
            }
            in.translation = finiteVec3(t) ? flip(t) : Vec3{};
            in.rotation    = finiteQuat(r) ? flip(r).normalized() : Quat::identity();
            in.scale       = finiteVec3(s) ? s : Vec3{ 1, 1, 1 };

            for (const JsonValue& c : n["children"].asArray())
            {
                u32 ci = 0;
                if (!jsonIndex(c, nodes.size(), ci)) { out.error = std::format("Out-of-range child index on node {}", i); return out; }
                in.children.push_back(ci);
                isChild[ci] = true;
                nodeParent[ci] = static_cast<i32>(i);
            }
        }

        // Cycle detection & topological order of nodes (parents always precede children).
        std::vector<u8> visitColor(nodes.size(), 0);  // 0=unvisited, 1=visiting, 2=done
        std::vector<u32> topoNodes;
        topoNodes.reserve(nodes.size());
        {
            bool hasCycle = false;
            auto dfs = [&](auto&& self, u32 u) -> void {
                visitColor[u] = 1;
                for (u32 c : out.nodes[u].children)
                {
                    if (visitColor[c] == 1) { hasCycle = true; return; }
                    if (visitColor[c] == 0) self(self, c);
                    if (hasCycle) return;
                }
                visitColor[u] = 2;
                topoNodes.push_back(u);
            };
            for (u32 i = 0; i < nodes.size(); ++i)
                if (visitColor[i] == 0) { dfs(dfs, i); if (hasCycle) break; }
            if (hasCycle) { out.error = "Cycle detected in glTF node hierarchy"; return out; }
            std::reverse(topoNodes.begin(), topoNodes.end());
        }

        // Global rest-pose matrices for every node (in Acheron LH scene space).
        std::vector<Mat4> restNodeWorld(nodes.size(), Mat4::identity());
        for (u32 u : topoNodes)
        {
            const Mat4 loc = Mat4::trs(out.nodes[u].translation, out.nodes[u].rotation, out.nodes[u].scale);
            const i32 p = nodeParent[u];
            restNodeWorld[u] = (p >= 0) ? (loc * restNodeWorld[static_cast<usize>(p)]) : loc;
        }

        // ---- skins (multiple skins, intermediate nodes, parent scale/up-axis folding) ---
        struct SkinRecord
        {
            u64 skeletonId{ 0 };
            std::vector<u32> jointNodes;                  // in SkeletonAsset bone order (topologically sorted)
            std::vector<i32> boneParent;                  // parent bone index in SkeletonAsset
            std::unordered_map<u32, i32> nodeToBone;      // glTF node index -> SkeletonAsset bone index
            std::unordered_set<u32> relevantNodes;        // joints + all ancestors/intermediates affecting joints
            std::vector<u32> oldToNewJoint;               // original glTF joint index -> sorted bone index
        };

        if (g.contains("skins") && !g["skins"].isArray()) { out.error = "glTF skins must be an array"; return out; }
        const auto& skins = g["skins"].asArray();
        std::vector<SkinRecord> skinRecords;
        skinRecords.reserve(skins.size());
        std::vector<u64> skinIds(skins.size(), 0);
        const Mat4 zFlip = Mat4::scale({ 1.0f, 1.0f, -1.0f });

        auto buildSkeletonFromNodeList = [&](const std::string& skelPath, const std::string& skelName,
                                             const std::vector<u32>& rawJointNodes,
                                             const Accessor* ibmAcc,
                                             SkinRecord& rec) -> u64 {
            const usize jCount = rawJointNodes.size();
            std::unordered_map<u32, usize> rawNodeToIdx;
            rawNodeToIdx.reserve(jCount);
            for (usize ji = 0; ji < jCount; ++ji) rawNodeToIdx[rawJointNodes[ji]] = ji;

            // Find nearest ancestor joint for each raw joint (skipping intermediate non-joint nodes).
            std::vector<i32> rawParent(jCount, -1);
            for (usize ji = 0; ji < jCount; ++ji)
            {
                i32 p = nodeParent[rawJointNodes[ji]];
                while (p >= 0)
                {
                    if (auto it = rawNodeToIdx.find(static_cast<u32>(p)); it != rawNodeToIdx.end())
                    {
                        rawParent[ji] = static_cast<i32>(it->second);
                        break;
                    }
                    p = nodeParent[static_cast<usize>(p)];
                }
            }

            // Topological sort of joints (parent < child), preserving input order when already sorted.
            std::vector<usize> sortedRaw;
            sortedRaw.reserve(jCount);
            std::vector<u8> placed(jCount, 0);
            auto place = [&](auto&& self, usize ji) -> void {
                if (placed[ji]) return;
                if (rawParent[ji] >= 0) self(self, static_cast<usize>(rawParent[ji]));
                placed[ji] = 1;
                sortedRaw.push_back(ji);
            };
            for (usize ji = 0; ji < jCount; ++ji) place(place, ji);

            rec.oldToNewJoint.assign(jCount, 0);
            for (usize newIdx = 0; newIdx < jCount; ++newIdx)
                rec.oldToNewJoint[sortedRaw[newIdx]] = static_cast<u32>(newIdx);

            SkeletonAsset sa{};
            sa.name = skelName;
            sa.bones.reserve(jCount);
            rec.jointNodes.resize(jCount);
            rec.boneParent.resize(jCount, -1);

            for (usize newIdx = 0; newIdx < jCount; ++newIdx)
            {
                const usize oldIdx = sortedRaw[newIdx];
                const u32 ni = rawJointNodes[oldIdx];
                const i32 pBone = rawParent[oldIdx] >= 0 ? static_cast<i32>(rec.oldToNewJoint[static_cast<usize>(rawParent[oldIdx])]) : -1;
                rec.jointNodes[newIdx] = ni;
                rec.boneParent[newIdx] = pBone;
                rec.nodeToBone[ni]     = static_cast<i32>(newIdx);

                // Mark node and all its ancestors (intermediates + armature/up-axis/scale parents) as relevant.
                for (i32 cur = static_cast<i32>(ni); cur >= 0; cur = nodeParent[static_cast<usize>(cur)])
                    rec.relevantNodes.insert(static_cast<u32>(cur));

                // Effective local rest transform: folds intermediate non-joint nodes AND root ancestor scale/up-axis!
                const Mat4 effLocal = (pBone >= 0)
                    ? (restNodeWorld[ni] * restNodeWorld[rec.jointNodes[static_cast<usize>(pBone)]].inverse())
                    : restNodeWorld[ni];

                BoneInfo bi{};
                bi.name        = out.nodes[ni].name;
                bi.parentIndex = pBone;
                decomposeMat4(effLocal, bi.restPosition, bi.restRotation, bi.restScale);
                if (ibmAcc && oldIdx < ibmAcc->count)
                {
                    Mat4 m{};
                    for (u32 k = 0; k < 16; ++k) (&m.m._11)[k] = ibmAcc->get(static_cast<u32>(oldIdx), k);
                    bi.inverseBindMatrix = zFlip * m * zFlip;
                }
                else
                {
                    bi.inverseBindMatrix = restNodeWorld[ni].inverse();
                }
                sa.bones.push_back(std::move(bi));
            }

            const u64 sid = addSkeleton(skelPath, std::move(sa));
            rec.skeletonId = sid;
            return sid;
        };

        for (usize si = 0; si < skins.size(); ++si)
        {
            const JsonValue& sk = skins[si];
            if (!sk.isObject() || !sk["joints"].isArray()) { out.error = std::format("Invalid glTF skin {}", si); return out; }
            const auto& joints = sk["joints"].asArray();
            if (joints.empty()) { skinRecords.emplace_back(); continue; }

            std::vector<u32> rawJointNodes;
            rawJointNodes.reserve(joints.size());
            std::unordered_set<u32> seen;
            for (usize ji = 0; ji < joints.size(); ++ji)
            {
                u32 ni = 0;
                if (!jsonIndex(joints[ji], nodes.size(), ni)) { out.error = std::format("Out-of-range joint {} in skin {}", ji, si); return out; }
                if (!seen.insert(ni).second) { out.error = std::format("Duplicate joint node {} in skin {}", ni, si); return out; }
                rawJointNodes.push_back(ni);
            }

            Accessor ibm{};
            bool hasIbm = false;
            if (sk.contains("inverseBindMatrices"))
            {
                u32 ibmIdx = 0;
                if (!jsonIndex(sk["inverseBindMatrices"], accessorsArr.size(), ibmIdx) ||
                    !accessor(ibmIdx, ibm) || ibm.components != 16 || ibm.count < joints.size())
                {
                    out.error = std::format("Invalid inverseBindMatrices accessor in skin {}", si);
                    return out;
                }
                hasIbm = true;
            }

            SkinRecord rec{};
            const std::string skelName = sk["name"].isString() ? sk["name"].asString() : std::format("{} skeleton {}", out.name, si);
            const u64 sid = buildSkeletonFromNodeList(std::format("{}#skin{}", file, si), skelName, rawJointNodes, hasIbm ? &ibm : nullptr, rec);
            skinIds[si] = sid;
            if (sid) out.skeletons.push_back(sid);
            skinRecords.push_back(std::move(rec));
        }

        // Map each mesh index to its skin index (if any node binds that mesh with a skin) so we can remap joint weights.
        std::unordered_map<u32, u32> meshToSkin;
        for (usize i = 0; i < nodes.size(); ++i)
        {
            u32 skinIdx = 0;
            if (nodes[i].contains("skin") && jsonIndex(nodes[i]["skin"], skinIds.size(), skinIdx))
            {
                out.nodes[i].skeletonId = skinIds[skinIdx];
                u32 meshIdx = 0;
                if (nodes[i].contains("mesh") && jsonIndex(nodes[i]["mesh"], g["meshes"].asArray().size(), meshIdx))
                    meshToSkin.try_emplace(meshIdx, skinIdx);
            }
        }

        // ---- textures (lazily, with the colour space their usage needs) ----------------
        const auto& texturesArr = g["textures"].asArray();
        const auto& imagesArr   = g["images"].asArray();
        std::map<std::pair<u32, TextureKind>, u64> textureCache;
        // T16.7: an opacity map beside a colour map without alpha (x_diff_4k.jpg, x_alpha_4k.png), as scan libraries ship them.
        const auto alphaBeside = [&](const std::string& uri) -> std::filesystem::path {
            for (const char* word : { "_diff", "_diffuse", "_basecolor", "_albedo", "_color", "_col" })
            {
                const auto at = uri.rfind(word);
                if (at == std::string::npos) continue;
                const std::string end = uri.substr(at + std::strlen(word));
                for (const char* alpha : { "_alpha", "_opacity" })
                    for (const char* ext : { ".png", ".jpg" })
                    {
                        const std::filesystem::path p = dir / urlDecode(uri.substr(0, at) + alpha + end.substr(0, end.rfind('.')) + ext);
                        std::error_code ec;
                        if (std::filesystem::exists(p, ec)) return p;
                    }
            }
            return {};
        };
        const auto pngWithAlpha = [](const u8* p, usize n) { return n > 25 && p[0] == 0x89 && p[1] == 'P' && (p[25] == 4 || p[25] == 6); };
        // T16.8: a picture with holes; the colour of its solid parts goes on under them.
        constexpr u64 kFilled = 0x46494c4c31ull;  // part of the key of the cooked file
        const auto cutPicture = [&](const std::string& path, const std::string& name, TextureKind kind, const u8* p, usize n) {
            return addTextureSource(path, name, kind, hashBytes(p, n, kFilled), [&](std::vector<u8>& rgba, u32& w, u32& h) {
                if (!decodeImageMemory(p, n, rgba, w, h)) return false;
                fillCutoutColor(rgba, w, h);
                return true;
            });
        };
        // `alpha`: the material has holes; says whether the texture has an alpha that names them.
        auto texture = [&](const JsonValue& texInfo, TextureKind kind, bool* alpha = nullptr) -> u64 {
            const bool srgb = kind == TextureKind::Color;
            if (!texInfo.isObject()) return 0;
            u32 texIndex = 0;
            if (!jsonIndex(texInfo["index"], texturesArr.size(), texIndex)) return 0;
            const JsonValue& t = texturesArr[texIndex];
            if (!t.isObject() || !t.contains("source")) return 0;
            u32 img = 0;
            if (!jsonIndex(t["source"], imagesArr.size(), img)) return 0;
            const auto key = std::make_pair(img, kind);
            if (!alpha) if (auto it = textureCache.find(key); it != textureCache.end()) return it->second;

            const JsonValue& image = imagesArr[img];
            std::string sub = std::format("{}#image{}{}", file, img, srgb ? "" : "_linear");
            const std::string name = image["name"].isString() ? image["name"].asString() : std::format("{} image {}", out.name, img);
            u64 id = 0;
            if (image.contains("bufferView"))
            {
                u32 bvIdx = 0;
                u32 stride = 0;
                usize len  = 0;
                if (jsonIndex(image["bufferView"], bufferViewsArr.size(), bvIdx))
                    if (const u8* p = bufferView(bvIdx, stride, len))
                    {
                        if (alpha) *alpha = pngWithAlpha(p, len);
                        id = alpha && *alpha ? cutPicture(sub, name, kind, p, len) : loadTextureMemory(sub, name, p, len, kind);
                    }
            }
            else
            {
                const std::string uri = image["uri"].asString();
                if (uri.starts_with("data:"))
                {
                    const auto comma = uri.find(',');
                    if (comma != std::string::npos)
                    {
                        const auto data = base64Decode(std::string_view(uri).substr(comma + 1));
                        if (alpha) *alpha = pngWithAlpha(data.data(), data.size());
                        id = alpha && *alpha ? cutPicture(sub, name, kind, data.data(), data.size()) : loadTextureMemory(sub, name, data.data(), data.size(), kind);
                    }
                }
                else if (!uri.empty())
                {
                    if (auto data = readAll(dir / urlDecode(uri)))
                    {
                        if (alpha) *alpha = pngWithAlpha(data->data(), data->size());
                        const std::filesystem::path beside = alpha && !*alpha ? alphaBeside(uri) : std::filesystem::path{};
                        const auto holes = beside.empty() ? std::nullopt : readAll(beside);
                        if (holes)
                        {
                            *alpha = true;
                            sub += "_cut";
                            id = addTextureSource(sub, name, kind, hashBytes(holes->data(), holes->size(), hashBytes(data->data(), data->size(), kFilled)),
                                [&](std::vector<u8>& rgba, u32& w, u32& h) {
                                    std::vector<u8> a;
                                    u32 aw = 0, ah = 0;
                                    if (!decodeImageMemory(data->data(), data->size(), rgba, w, h) || !decodeImageMemory(holes->data(), holes->size(), a, aw, ah)) return false;
                                    for (u32 y = 0; y < h; ++y)
                                        for (u32 x = 0; x < w; ++x)
                                            rgba[(usize{ y } * w + x) * 4 + 3] = a[(usize{ y * ah / h } * aw + x * aw / w) * 4];
                                    fillCutoutColor(rgba, w, h);
                                    return true;
                                });
                        }
                        else id = alpha && *alpha ? cutPicture(sub, name, kind, data->data(), data->size()) : loadTextureMemory(sub, name, data->data(), data->size(), kind);
                    }
                }
            }
            if (id) ++out.textureCount;
            if (!alpha) textureCache[key] = id;
            return id;
        };

        // ---- materials ------------------------------------------------------------------
        std::vector<u64> materials;
        std::vector<u8> leafy;  // T16.7: cut out by its texture
        struct UvTransform { f32 a{ 1 }, b{ 0 }, c{ 0 }, d{ 1 }, x{ 0 }, y{ 0 }; bool any{ false }; };
        std::vector<UvTransform> uvOf;  // T16.7: KHR_texture_transform of the colour texture, put into the vertices of its meshes
        const auto& mats = g["materials"].asArray();
        for (usize i = 0; i < mats.size(); ++i)
        {
            const JsonValue& m  = mats[i];
            const JsonValue& pbr = m["pbrMetallicRoughness"];
            MaterialAsset ma{};
            ma.name = m["name"].isString() ? m["name"].asString() : std::format("{} material {}", out.name, i);
            if (pbr["baseColorFactor"].isArray())
            {
                const JsonValue& c = pbr["baseColorFactor"];
                ma.baseColor = { c[0].asFloat(1), c[1].asFloat(1), c[2].asFloat(1) };
                ma.opacity   = c[3].asFloat(1);
            }
            else
            {
                ma.baseColor = { 1, 1, 1 };
            }
            ma.metallic  = pbr["metallicFactor"].asFloat(1.0f);
            ma.roughness = pbr["roughnessFactor"].asFloat(1.0f);
            if (m["emissiveFactor"].isArray())
            {
                const JsonValue& e = m["emissiveFactor"];
                ma.emissive = { e[0].asFloat(), e[1].asFloat(), e[2].asFloat() };
                ma.emissiveIntensity = (ma.emissive.lengthSq() > 0.0f) ? 1.0f : 0.0f;
            }
            // T16.7: MASK and BLEND with an alpha in the texture are cut-outs (leaves); BLEND without one is glass.
            const std::string alphaMode = m["alphaMode"].asString();
            // T16.8: some files forget the mode although the picture of the holes lies beside the colour picture.
            const auto forgotten = [&] {
                u32 at = 0;
                if (!alphaMode.empty() || !jsonIndex(pbr["baseColorTexture"]["index"], texturesArr.size(), at) || !jsonIndex(texturesArr[at]["source"], imagesArr.size(), at)) return false;
                const std::string uri = imagesArr[at]["uri"].asString();
                return !uri.empty() && !uri.starts_with("data:") && !alphaBeside(uri).empty();
            };
            bool holes = false;
            ma.baseColorTexture.id         = texture(pbr["baseColorTexture"], TextureKind::Color, alphaMode == "MASK" || alphaMode == "BLEND" || forgotten() ? &holes : nullptr);
            ma.cutout                      = holes || alphaMode == "MASK";
            ma.translucent                 = alphaMode == "BLEND" && !ma.cutout && ma.opacity < 0.999f;
            if (const JsonValue& tt = pbr["baseColorTexture"]["extensions"]["KHR_texture_transform"]; tt.isObject())
            {
                UvTransform u{};
                const f32 sx = tt["scale"][0].asFloat(1), sy = tt["scale"][1].asFloat(1), r = tt["rotation"].asFloat(0);
                u = { std::cos(r) * sx, std::sin(r) * sy, -std::sin(r) * sx, std::cos(r) * sy, tt["offset"][0].asFloat(0), tt["offset"][1].asFloat(0), true };
                uvOf.push_back(u);
            }
            else uvOf.emplace_back();
            ma.metallicRoughnessTexture.id = texture(pbr["metallicRoughnessTexture"], TextureKind::Linear);
            ma.normalTexture.id            = texture(m["normalTexture"], TextureKind::Normal);
            ma.emissiveTexture.id          = texture(m["emissiveTexture"], TextureKind::Color);
            if (ma.emissiveTexture.isValid() && ma.emissiveIntensity == 0.0f) ma.emissiveIntensity = 1.0f;
            if (const f32 strength = m["extensions"]["KHR_materials_emissive_strength"]["emissiveStrength"].asFloat(1.0f); strength != 1.0f) ma.emissiveIntensity *= strength;
            if (m["normalTexture"].isObject()) ma.normalStrength = m["normalTexture"]["scale"].asFloat(1.0f);
            leafy.push_back(ma.cutout);
            if (ma.cutout)  // a plant by its name: light shines through leaves
            {
                std::string name = m["name"].asString();
                std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                for (const char* plant : { "leaf", "leaves", "grass", "foliage", "shrub", "bush", "fern", "plant", "flower", "ivy", "petal", "twig", "needle", "weed", "moss", "dandelion", "celandine" })
                    if (name.find(plant) != std::string::npos)
                    {
                        ma.shadingModel     = ShadingModel::TwoSidedFoliage;
                        ma.subsurfaceColor  = { 1.0f, 0.95f, 0.55f };
                        ma.subsurfaceRadius = 0.8f;
                        break;
                    }
            }
            materials.push_back(addMaterial(std::format("{}#material{}", file, i), std::move(ma)));
            ++out.materialCount;
        }

        // ---- meshes ---------------------------------------------------------------------
        const auto morphName = [](const JsonValue& mesh, usize i) {
            const JsonValue& names = mesh["extras"]["targetNames"];
            return names.isArray() && i < names.size() && names[i].isString() ? names[i].asString() : std::format("Morph {}", i);
        };
        constexpr u32 kCookTriangles = 8192, kLeafTriangles = 128, kCookVersion = 5;
        const auto accessorCount = [&](const JsonValue& ref) -> u32 {
            u32 i = 0;
            return jsonIndex(ref, accessorsArr.size(), i) ? accessorsArr[i]["count"].asUint(0) : 0;
        };
        u64 geometryHash = 0;
        const auto sourceHash = [&] {  // the text and the buffers; the path does not matter
            if (geometryHash) return geometryHash;
            geometryHash = hashBytes(jsonText.data(), jsonText.size());
            for (const auto& b : buffers) geometryHash = hashBytes(b.data(), b.size(), geometryHash);
            return geometryHash;
        };
        std::vector<std::vector<std::pair<u64, u64>>> meshPrims;
        const auto& meshes = g["meshes"].asArray();
        // T16.7: exporters mark nearly everything double-sided, which only matters for open sheets (sails, rope strips, banners).
        // Those have many edges with a triangle on one side only; closed bodies and large scans have few and keep the cheaper path.
        {
            constexpr u32 kMaxSheetTriangles = 100000;
            constexpr f32 kSheetShare = 0.15f;
            std::vector<std::pair<u32, u32>> edges(materials.size());  // open edges, triangles
            std::unordered_map<u64, u32> points;
            std::vector<u32> weld;
            std::vector<u64> sides;
            for (const JsonValue& mesh : meshes)
                for (const JsonValue& p : mesh["primitives"].asArray())
                {
                    u32 mat = 0, at = 0;
                    if (p["mode"].asUint(4) != 4 || !jsonIndex(p["material"], materials.size(), mat) || !mats[mat]["doubleSided"].asBool(false)) continue;
                    const MaterialAsset* asset = material(materials[mat]);
                    Accessor pos{}, idx{};
                    if (!asset || asset->cutout || asset->translucent) continue;
                    if (!jsonIndex(p["attributes"]["POSITION"], accessorsArr.size(), at) || !accessor(at, pos) || pos.components < 3) continue;
                    if (!jsonIndex(p["indices"], accessorsArr.size(), at) || !accessor(at, idx) || idx.count > kMaxSheetTriangles * 3) continue;
                    points.clear();
                    weld.resize(pos.count);
                    for (u32 i = 0; i < pos.count; ++i)
                    {
                        const f32 xyz[3]{ pos.get(i, 0), pos.get(i, 1), pos.get(i, 2) };
                        weld[i] = points.try_emplace(hashBytes(xyz, sizeof(xyz)), static_cast<u32>(points.size())).first->second;
                    }
                    sides.clear();
                    for (u32 t = 0; t + 2 < idx.count; t += 3)
                        for (u32 e = 0; e < 3; ++e)
                        {
                            const u32 a = idx.getIndex(t + e), b = idx.getIndex(t + (e + 1) % 3);
                            if (a >= pos.count || b >= pos.count) continue;  // reported below
                            sides.push_back((u64((std::min)(weld[a], weld[b])) << 32) | (std::max)(weld[a], weld[b]));
                        }
                    std::ranges::sort(sides);
                    for (usize i = 0; i < sides.size();)
                    {
                        usize n = i + 1;
                        while (n < sides.size() && sides[n] == sides[i]) ++n;
                        edges[mat].first += n - i == 1;
                        i = n;
                    }
                    edges[mat].second += idx.count / 3;
                }
            for (usize i = 0; i < edges.size(); ++i)
                if (edges[i].second && static_cast<f32>(edges[i].first) > kSheetShare * static_cast<f32>(edges[i].second))
                    if (MaterialAsset* asset = material(materials[i])) asset->cutout = true;
        }
        for (usize mi = 0; mi < meshes.size(); ++mi)
        {
            std::vector<std::pair<u64, u64>> prims;
            const auto& primitives = meshes[mi]["primitives"].asArray();
            const SkinRecord* meshSkin = nullptr;
            if (auto it = meshToSkin.find(static_cast<u32>(mi)); it != meshToSkin.end() && it->second < skinRecords.size())
                meshSkin = &skinRecords[it->second];

            for (usize pi = 0; pi < primitives.size(); ++pi)
            {
                const JsonValue& p = primitives[pi];
                if (p["mode"].asUint(4) != 4) continue;  // triangles only
                const JsonValue& attrs = p["attributes"];
                Accessor pos{}, nrm{}, tan{}, uv{}, idx{}, jnt{}, wgt{};
                u32 accIdx = 0;
                if (!attrs.contains("POSITION") || !jsonIndex(attrs["POSITION"], accessorsArr.size(), accIdx) || !accessor(accIdx, pos) || pos.components < 3)
                {
                    out.error = std::format("Invalid POSITION accessor on mesh {} primitive {}", mi, pi);
                    return out;
                }
                const bool hasN = attrs.contains("NORMAL") && jsonIndex(attrs["NORMAL"], accessorsArr.size(), accIdx) && accessor(accIdx, nrm) && nrm.count == pos.count && nrm.components >= 3;
                const bool hasT = attrs.contains("TANGENT") && jsonIndex(attrs["TANGENT"], accessorsArr.size(), accIdx) && accessor(accIdx, tan) && tan.count == pos.count && tan.components >= 4;
                const bool hasUv = attrs.contains("TEXCOORD_0") && jsonIndex(attrs["TEXCOORD_0"], accessorsArr.size(), accIdx) && accessor(accIdx, uv) && uv.count == pos.count && uv.components >= 2;
                u32 jntIdx = 0, wgtIdx = 0;
                const bool hasSkin = attrs.contains("JOINTS_0") && attrs.contains("WEIGHTS_0") &&
                                     jsonIndex(attrs["JOINTS_0"], accessorsArr.size(), jntIdx) && accessor(jntIdx, jnt) && jnt.count == pos.count && jnt.components >= 4 &&
                                     jsonIndex(attrs["WEIGHTS_0"], accessorsArr.size(), wgtIdx) && accessor(wgtIdx, wgt) && wgt.count == pos.count && wgt.components >= 4;

                const std::string meshName = meshes[mi]["name"].isString() ? meshes[mi]["name"].asString() : std::format("{} mesh {}", out.name, mi);
                const std::string meshPath = std::format("{}#mesh{}/{}", file, mi, pi);
                const std::string partName = primitives.size() > 1 ? std::format("{} [{}]", meshName, pi) : meshName;
                u32 matIndex = kInvalidIndex;
                if (p.contains("material")) (void)jsonIndex(p["material"], materials.size(), matIndex);

                // T16.7: a large rigid mesh is cooked once into streaming clusters (T10.5) and comes from the derived data cache
                // from then on: scans have hundreds of thousands of triangles.
                // Leaves always, for the levels that keep their area.
                const bool leaves = matIndex < leafy.size() && leafy[matIndex];
                std::filesystem::path cooked;
                if (const auto& targets = p["targets"].asArray(); !hasSkin && targets.empty() && (p.contains("indices") ? accessorCount(p["indices"]) : pos.count) >= (leaves ? kLeafTriangles : kCookTriangles) * 3)
                {
                    cooked = derivedDataDirectory() / "Clusters" / std::format("gltf_{:016x}_{}_{}_v{}{}.achmesh", sourceHash(), mi, pi, kCookVersion, leaves ? "_leaves" : "");
                    std::error_code ec;
                    const u64 size = std::filesystem::exists(cooked, ec) ? std::filesystem::file_size(cooked, ec) : 0;
                    if (const u64 meshId = size ? loadCookedMeshFile(*this, meshPath, partName, cooked.string(), 0, size) : 0)
                    {
                        prims.emplace_back(meshId, matIndex < materials.size() ? materials[matIndex] : defaultMaterial);
                        ++out.meshCount;
                        continue;
                    }
                }

                MeshData md;
                md.vertices.resize(pos.count);
                if (hasSkin) md.skinWeights.resize(pos.count);
                for (u32 i = 0; i < pos.count; ++i)
                {
                    Vertex& v = md.vertices[i];
                    v.position = flip(Vec3(pos.get(i, 0), pos.get(i, 1), pos.get(i, 2)));
                    if (hasN) v.normal = flip(Vec3(nrm.get(i, 0), nrm.get(i, 1), nrm.get(i, 2)));
                    if (hasT) v.tangent = Vec4(flip(Vec3(tan.get(i, 0), tan.get(i, 1), tan.get(i, 2))), -tan.get(i, 3));
                    if (hasUv) v.uv = { uv.get(i, 0), uv.get(i, 1) };
                    if (hasSkin)
                    {
                        SkinWeight& sw = md.skinWeights[i];
                        f32 sum = 0.0f;
                        for (u32 k = 0; k < 4; ++k)
                        {
                            u32 rawJ = static_cast<u32>((std::max)(0.0f, jnt.get(i, k)));
                            if (meshSkin && !meshSkin->oldToNewJoint.empty())
                                rawJ = rawJ < meshSkin->oldToNewJoint.size() ? meshSkin->oldToNewJoint[rawJ] : 0u;
                            sw.joints[k]  = rawJ;
                            sw.weights[k] = (std::max)(0.0f, wgt.get(i, k));
                            sum += sw.weights[k];
                        }
                        if (sum > 1e-5f) for (f32& ww : sw.weights) ww /= sum;
                        else { sw.weights[0] = 1.0f; sw.weights[1] = sw.weights[2] = sw.weights[3] = 0.0f; }
                    }
                }
                if (p.contains("indices"))
                {
                    if (!jsonIndex(p["indices"], accessorsArr.size(), accIdx) || !accessor(accIdx, idx))
                    {
                        out.error = std::format("Invalid indices accessor on mesh {} primitive {}", mi, pi);
                        return out;
                    }
                    md.indices.resize(idx.count);
                    for (u32 i = 0; i < idx.count; ++i)
                    {
                        const u32 vi = idx.getIndex(i);
                        if (vi >= pos.count) { out.error = std::format("Index {} out of vertex bounds ({}) on mesh {}", vi, pos.count, mi); return out; }
                        md.indices[i] = vi;
                    }
                }
                else
                {
                    md.indices.resize(pos.count);
                    for (u32 i = 0; i < pos.count; ++i) md.indices[i] = i;
                }
                // Mirroring flips winding: restore clockwise-front order.
                for (usize t = 0; t + 2 < md.indices.size(); t += 3) std::swap(md.indices[t + 1], md.indices[t + 2]);
                if (u32 mat = 0; p.contains("material") && jsonIndex(p["material"], uvOf.size(), mat) && uvOf[mat].any)
                    for (Vertex& v : md.vertices)
                    {
                        const UvTransform& u = uvOf[mat];
                        v.uv = { u.a * v.uv.x + u.b * v.uv.y + u.x, u.c * v.uv.x + u.d * v.uv.y + u.y };
                    }
                if (!hasN) computeNormals(md);
                if (!hasT) computeTangents(md);
                // T16.8: leaves flutter where the plant bends like a tree (packTreeWind).
                if (const MaterialAsset* leaf = leaves && matIndex < materials.size() ? material(materials[matIndex]) : nullptr; leaf && leaf->shadingModel == ShadingModel::TwoSidedFoliage)
                    for (Vertex& v : md.vertices) v.tangent.w = world::packTreeWind(v.tangent.w, 0.0f, 0.0f, 0.7f);

                // T13.6: morph targets, sparse. Their names are a convention of the exporters.
                bool morphNormals = true;
                const auto& targets = p["targets"].asArray();
                for (usize ti = 0; ti < targets.size(); ++ti)
                {
                    Accessor dp{}, dn{};
                    MorphTarget t{};
                    t.name = morphName(meshes[mi], ti);
                    u32 dpIdx = 0, dnIdx = 0;
                    const bool moves = targets[ti].contains("POSITION") && jsonIndex(targets[ti]["POSITION"], accessorsArr.size(), dpIdx) && accessor(dpIdx, dp) && dp.count == pos.count && dp.components >= 3;
                    const bool turns = targets[ti].contains("NORMAL") && jsonIndex(targets[ti]["NORMAL"], accessorsArr.size(), dnIdx) && accessor(dnIdx, dn) && dn.count == pos.count && dn.components >= 3;
                    morphNormals &= turns || !moves;
                    for (u32 i = 0; i < pos.count && moves; ++i)
                    {
                        const Vec3 d = flip(Vec3(dp.get(i, 0), dp.get(i, 1), dp.get(i, 2)));
                        const Vec3 n = turns ? flip(Vec3(dn.get(i, 0), dn.get(i, 1), dn.get(i, 2))) : Vec3{};
                        if (d.lengthSq() > 1e-14f || n.lengthSq() > 1e-8f) t.deltas.push_back({ i, d, n });
                    }
                    md.morphs.push_back(std::move(t));  // also when empty: animations count them
                }
                if (!morphNormals) computeMorphNormals(md);

                u64 meshId = 0;
                if (!cooked.empty())
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    const usize triangles = md.indices.size() / 3;
                    std::error_code ec;
                    if (cookStreamedMeshFile(md, cooked, leaves)) meshId = loadCookedMeshFile(*this, meshPath, partName, cooked.string(), 0, std::filesystem::file_size(cooked, ec));
                    ACH_LOG_INFO("Assets", "Cooked '{}': {} triangles in streaming clusters, {:.0f} ms.", partName, triangles, std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count());
                }
                if (!meshId) meshId = addMesh(meshPath, partName, std::move(md));
                if (!meshId) continue;
                prims.emplace_back(meshId, matIndex < materials.size() ? materials[matIndex] : defaultMaterial);
                ++out.meshCount;
            }
            meshPrims.push_back(std::move(prims));
        }
        for (usize i = 0; i < nodes.size(); ++i)
        {
            u32 mesh = 0;
            if (nodes[i].contains("mesh") && jsonIndex(nodes[i]["mesh"], meshPrims.size(), mesh))
                out.nodes[i].primitives = meshPrims[mesh];
        }

        // ---- animations (STEP, LINEAR, CUBICSPLINE; resampled, compressed, multi-skin) --
        if (g.contains("animations") && !g["animations"].isArray()) { out.error = "glTF animations must be an array"; return out; }
        const auto& anims = g["animations"].asArray();
        u32 synthSkelCounter = 0;

        for (usize ai = 0; ai < anims.size(); ++ai)
        {
            const JsonValue& an = anims[ai];
            if (!an.isObject()) { out.error = std::format("Invalid animation {}", ai); return out; }
            const auto& samplers = an["samplers"].asArray();
            const auto& channels = an["channels"].asArray();
            const std::string baseAnimName = an["name"].isString() ? an["name"].asString() : std::format("{} anim {}", out.name, ai);

            std::vector<RawChannel> rawTrs;
            std::vector<MorphTrack> morphTracks;
            f32 duration = 0.0f;

            for (usize ci = 0; ci < channels.size(); ++ci)
            {
                const JsonValue& ch = channels[ci];
                if (!ch.isObject()) { out.error = std::format("Invalid channel {} in animation {}", ci, ai); return out; }
                const JsonValue& tgt = ch["target"];
                if (!tgt.isObject()) { out.error = std::format("Missing target in animation {} channel {}", ai, ci); return out; }
                if (!tgt.contains("node")) continue;  // glTF spec allows target without node (ignore channel)
                u32 targetNode = 0;
                if (!jsonIndex(tgt["node"], nodes.size(), targetNode))
                {
                    out.error = std::format("Out-of-range target node in animation {} channel {}", ai, ci);
                    return out;
                }
                const std::string targetPath = tgt["path"].asString();
                u32 samplerIdx = 0;
                if (!jsonIndex(ch["sampler"], samplers.size(), samplerIdx) || !samplers[samplerIdx].isObject())
                {
                    out.error = std::format("Invalid sampler index in animation {} channel {}", ai, ci);
                    return out;
                }
                const JsonValue& samp = samplers[samplerIdx];
                u32 inIdx = 0, outIdx = 0;
                Accessor inAcc{}, outAcc{};
                if (!jsonIndex(samp["input"], accessorsArr.size(), inIdx) || !accessor(inIdx, inAcc) || inAcc.components != 1 ||
                    !jsonIndex(samp["output"], accessorsArr.size(), outIdx) || !accessor(outIdx, outAcc))
                {
                    out.error = std::format("Invalid sampler accessors in animation {} channel {}", ai, ci);
                    return out;
                }
                if (inAcc.count == 0) continue;

                GltfInterp interp = GltfInterp::Linear;
                if (samp.contains("interpolation"))
                {
                    const std::string im = samp["interpolation"].asString();
                    if (im == "STEP") interp = GltfInterp::Step;
                    else if (im == "CUBICSPLINE") interp = GltfInterp::CubicSpline;
                    else if (im != "LINEAR") { out.error = std::format("Unknown interpolation '{}' in animation {}", im, ai); return out; }
                }

                // Read and validate keyframe timestamps.
                std::vector<f32> times(inAcc.count);
                for (u32 k = 0; k < inAcc.count; ++k)
                {
                    const f32 tm = inAcc.get(k, 0);
                    if (!std::isfinite(tm)) { out.error = std::format("Non-finite timestamp in animation {}", ai); return out; }
                    times[k] = tm;
                    duration = (std::max)(duration, tm);
                }

                if (targetPath == "weights")
                {
                    u32 mesh = kInvalidIndex;
                    if (nodes[targetNode].contains("mesh")) (void)jsonIndex(nodes[targetNode]["mesh"], meshes.size(), mesh);
                    const usize count = mesh < meshes.size() ? meshes[mesh]["primitives"][0]["targets"].asArray().size() : 0;
                    if (count == 0) continue;
                    const u64 needed = static_cast<u64>(inAcc.count) * count * (interp == GltfInterp::CubicSpline ? 3ull : 1ull);
                    if (outAcc.count < needed)
                    {
                        out.error = std::format("Morph weights output accessor too small in animation {}", ai);
                        return out;
                    }
                    if (interp == GltfInterp::Linear)
                    {
                        for (usize t = 0; t < count; ++t)
                        {
                            MorphTrack mt{};
                            mt.name = morphName(meshes[mesh], t);
                            mt.hash = morphHash(mt.name);
                            mt.keys.reserve(inAcc.count);
                            for (u32 k = 0; k < inAcc.count; ++k)
                                mt.keys.push_back({ times[k], outAcc.get(static_cast<u32>(static_cast<u64>(k) * count + t), 0) });
                            morphTracks.push_back(std::move(mt));
                        }
                    }
                    else
                    {
                        // Resample STEP / CUBICSPLINE morph tracks cleanly.
                        RawChannel rc{};
                        rc.targetNode   = targetNode;
                        rc.path         = "weights";
                        rc.interp       = interp;
                        rc.strideFloats = static_cast<u32>(count);
                        rc.times        = std::move(times);
                        const usize totalVals = static_cast<usize>(needed);
                        rc.values.resize(totalVals);
                        for (usize v = 0; v < totalVals; ++v) rc.values[v] = outAcc.get(static_cast<u32>(v), 0);

                        const f32 fps = inferFrameRate({ rc });
                        const f32 chDur = rc.times.empty() ? 0.0f : rc.times.back();
                        const u32 numF = chDur > 1e-4f ? (std::max)(2u, static_cast<u32>(std::lround(chDur * fps)) + 1u) : 1u;
                        std::vector<MorphTrack> resampled(count);
                        for (usize t = 0; t < count; ++t)
                        {
                            resampled[t].name = morphName(meshes[mesh], t);
                            resampled[t].hash = morphHash(resampled[t].name);
                            resampled[t].keys.reserve(numF);
                        }
                        std::vector<f32> tmp(count, 0.0f);
                        for (u32 f = 0; f < numF; ++f)
                        {
                            const f32 tm = (numF <= 1) ? 0.0f : (f + 1 == numF ? chDur : chDur * static_cast<f32>(f) / static_cast<f32>(numF - 1));
                            evalRawChannel(rc, tm, tmp.data());
                            for (usize t = 0; t < count; ++t) resampled[t].keys.push_back({ tm, tmp[t] });
                        }
                        for (MorphTrack& mt : resampled) morphTracks.push_back(std::move(mt));
                    }
                    continue;
                }

                if (targetPath != "translation" && targetPath != "rotation" && targetPath != "scale") continue;
                const u32 expectComps = (targetPath == "rotation") ? 4u : 3u;
                const u64 needed = static_cast<u64>(inAcc.count) * (interp == GltfInterp::CubicSpline ? 3ull : 1ull);
                if (outAcc.components < expectComps || outAcc.count < needed)
                {
                    out.error = std::format("Animation {} channel {} output accessor mismatch", ai, ci);
                    return out;
                }
                RawChannel rc{};
                rc.targetNode   = targetNode;
                rc.path         = targetPath;
                rc.interp       = interp;
                rc.strideFloats = expectComps;
                rc.times        = std::move(times);
                rc.values.resize(static_cast<usize>(needed) * expectComps);
                for (u64 k = 0; k < needed; ++k)
                    for (u32 c = 0; c < expectComps; ++c)
                        rc.values[static_cast<usize>(k) * expectComps + c] = outAcc.get(static_cast<u32>(k), c);
                rawTrs.push_back(std::move(rc));
            }

            if (rawTrs.empty() && morphTracks.empty()) continue;

            // Morph-only animation (no bone TRS channels, e.g. T13.6 face morphs).
            if (rawTrs.empty())
            {
                AnimClipAsset clip{};
                clip.name      = baseAnimName;
                clip.duration  = duration > 0.0f ? duration : 1.0f;
                clip.frameRate = 30.0f;
                clip.looping   = !an["extras"]["looping"].isBool() || an["extras"]["looping"].asBool();
                clip.rootMotion = an["extras"]["rootMotion"].asBool();  // T26.11: Blender: custom properties of the action, exported with them
                clip.rootBone  = an["extras"]["rootBone"].asString();
                clip.morphs    = std::move(morphTracks);
                std::string assetPath = std::format("{}#anim{}", file, ai);
                if (!saveClipsDir.empty())
                {
                    const std::string diskPath = makeUniqueAnimPath(saveClipsDir, clip.name);
                    if (anim::saveAnimClipFile(diskPath, clip))
                    {
                        out.savedAnimPaths.push_back(diskPath);
                        if (!m_contentRoot.empty() && diskPath.starts_with(m_contentRoot))
                            assetPath = diskPath.substr(m_contentRoot.size());
                        else
                            assetPath = diskPath;
                    }
                }
                const u64 cid = addAnimClip(assetPath, std::move(clip));
                if (cid) { out.animClips.push_back(cid); out.clipSkeletons.push_back(0); }
                continue;
            }

            // Determine which skin(s) this animation drives.
            std::vector<usize> matchedSkins;
            for (usize si = 0; si < skinRecords.size(); ++si)
            {
                if (skinRecords[si].skeletonId == 0) continue;
                bool hits = false;
                for (const RawChannel& rc : rawTrs)
                {
                    if (skinRecords[si].relevantNodes.contains(rc.targetNode)) { hits = true; break; }
                }
                if (hits) matchedSkins.push_back(si);
            }

            // Clip without a skin (e.g. animation-only glTF with no mesh/skin): synthesize skeleton from animated subtree.
            if (matchedSkins.empty())
            {
                std::unordered_set<u32> animNodes;
                for (const RawChannel& rc : rawTrs) animNodes.insert(rc.targetNode);
                // Find top-most animated nodes (animated nodes with no animated ancestor).
                std::vector<u32> subRoots;
                for (u32 u : topoNodes)
                {
                    if (!animNodes.contains(u)) continue;
                    bool hasAnimAnc = false;
                    for (i32 p = nodeParent[u]; p >= 0; p = nodeParent[static_cast<usize>(p)])
                        if (animNodes.contains(static_cast<u32>(p))) { hasAnimAnc = true; break; }
                    if (!hasAnimAnc) subRoots.push_back(u);
                }
                // Collect every node inside those subtrees (preserving leaf joints even if un-animated).
                std::vector<u32> synthJoints;
                std::unordered_set<u32> inSynth;
                auto collectSub = [&](auto&& self, u32 u) -> void {
                    if (!inSynth.insert(u).second) return;
                    synthJoints.push_back(u);
                    for (u32 c : out.nodes[u].children) self(self, c);
                };
                for (u32 r : subRoots) collectSub(collectSub, r);

                if (!synthJoints.empty())
                {
                    SkinRecord synthRec{};
                    const std::string sPath = std::format("{}#synth_skin{}", file, synthSkelCounter);
                    const std::string sName = std::format("{} skeleton {}", out.name, synthSkelCounter);
                    ++synthSkelCounter;
                    const u64 sid = buildSkeletonFromNodeList(sPath, sName, synthJoints, nullptr, synthRec);
                    if (sid)
                    {
                        out.skeletons.push_back(sid);
                        matchedSkins.push_back(skinRecords.size());
                        skinRecords.push_back(std::move(synthRec));
                    }
                }
            }

            const f32 fps = inferFrameRate(rawTrs);
            const f32 clipDur = duration > 1e-4f ? duration : 1.0f;
            const u32 numFrames = (duration > 1e-4f) ? (std::max)(2u, static_cast<u32>(std::lround(duration * fps)) + 1u) : 2u;

            // Index TRS channels by node for fast per-frame evaluation.
            struct NodeChSet { const RawChannel* t{ nullptr }; const RawChannel* r{ nullptr }; const RawChannel* s{ nullptr }; };
            std::vector<NodeChSet> nodeCh(nodes.size());
            for (const RawChannel& rc : rawTrs)
            {
                if (rc.path == "translation") nodeCh[rc.targetNode].t = &rc;
                else if (rc.path == "rotation") nodeCh[rc.targetNode].r = &rc;
                else if (rc.path == "scale") nodeCh[rc.targetNode].s = &rc;
            }

            // Resample full node hierarchy once across all frames.
            std::vector<f32> frameTimes(numFrames, 0.0f);
            std::vector<std::vector<Mat4>> frameNodeWorld(numFrames, std::vector<Mat4>(nodes.size(), Mat4::identity()));
            for (u32 f = 0; f < numFrames; ++f)
            {
                const f32 tm = (duration <= 1e-4f) ? 0.0f : (f + 1 == numFrames ? duration : duration * static_cast<f32>(f) / static_cast<f32>(numFrames - 1));
                frameTimes[f] = tm;
                auto& world = frameNodeWorld[f];
                for (u32 u : topoNodes)
                {
                    Vec3 t = out.nodes[u].translation;
                    Quat r = out.nodes[u].rotation;
                    Vec3 s = out.nodes[u].scale;
                    if (nodeCh[u].t)
                    {
                        f32 v[3]{};
                        evalRawChannel(*nodeCh[u].t, tm, v);
                        t = flip(Vec3{ v[0], v[1], v[2] });
                    }
                    if (nodeCh[u].r)
                    {
                        f32 v[4]{ 0, 0, 0, 1 };
                        evalRawChannel(*nodeCh[u].r, tm, v);
                        r = flip(Quat{ v[0], v[1], v[2], v[3] }).normalized();
                    }
                    if (nodeCh[u].s)
                    {
                        f32 v[3]{ 1, 1, 1 };
                        evalRawChannel(*nodeCh[u].s, tm, v);
                        s = Vec3{ v[0], v[1], v[2] };
                    }
                    const Mat4 loc = Mat4::trs(t, r, s);
                    const i32 p = nodeParent[u];
                    world[u] = (p >= 0) ? (loc * world[static_cast<usize>(p)]) : loc;
                }
            }

            // Emit one resampled + compressed AnimClipAsset per matched skin.
            for (usize mi = 0; mi < matchedSkins.size(); ++mi)
            {
                const SkinRecord& rec = skinRecords[matchedSkins[mi]];
                const SkeletonAsset* skel = skeleton(rec.skeletonId);
                if (!skel) continue;

                AnimClipAsset clip{};
                clip.name      = matchedSkins.size() > 1 ? std::format("{} [{}]", baseAnimName, skel->name) : baseAnimName;
                clip.duration  = clipDur;
                clip.frameRate = fps;
                clip.looping   = !an["extras"]["looping"].isBool() || an["extras"]["looping"].asBool();
                clip.rootMotion = an["extras"]["rootMotion"].asBool();  // T26.11: Blender: custom properties of the action, exported with them
                clip.rootBone  = an["extras"]["rootBone"].asString();
                if (mi == 0 && !morphTracks.empty()) clip.morphs = morphTracks;

                const usize bCount = skel->bones.size();
                clip.tracks.reserve(bCount);
                for (usize bi = 0; bi < bCount; ++bi)
                {
                    const u32 ni = rec.jointNodes[bi];
                    const i32 pBone = rec.boneParent[bi];
                    BoneTrack bt{};
                    bt.boneIndex = static_cast<i32>(bi);
                    bt.boneName  = skel->bones[bi].name;
                    bt.positions.reserve(numFrames);
                    bt.rotations.reserve(numFrames);
                    bt.scales.reserve(numFrames);

                    bool posMoved = false, rotMoved = false, sclMoved = false;
                    const BoneInfo& rest = skel->bones[bi];
                    Quat prevQ = rest.restRotation;

                    for (u32 f = 0; f < numFrames; ++f)
                    {
                        const auto& world = frameNodeWorld[f];
                        const Mat4 eff = (pBone >= 0)
                            ? (world[ni] * world[rec.jointNodes[static_cast<usize>(pBone)]].inverse())
                            : world[ni];
                        Vec3 p{}, s{ 1, 1, 1 };
                        Quat q = Quat::identity();
                        decomposeMat4(eff, p, q, s);
                        // Keep shortest hemisphere continuity with previous frame.
                        if (f > 0 && (prevQ.x * q.x + prevQ.y * q.y + prevQ.z * q.z + prevQ.w * q.w) < 0.0f)
                        {
                            q.x = -q.x; q.y = -q.y; q.z = -q.z; q.w = -q.w;
                        }
                        prevQ = q;
                        if ((p - rest.restPosition).lengthSq() > 1e-10f) posMoved = true;
                        const f32 qDot = std::abs(q.x * rest.restRotation.x + q.y * rest.restRotation.y + q.z * rest.restRotation.z + q.w * rest.restRotation.w);
                        if (1.0f - qDot > 1e-7f) rotMoved = true;
                        if ((s - rest.restScale).lengthSq() > 1e-8f) sclMoved = true;

                        bt.positions.push_back({ frameTimes[f], p });
                        bt.rotations.push_back({ frameTimes[f], q });
                        bt.scales.push_back({ frameTimes[f], s });
                    }

                    if (!posMoved && !rotMoved && !sclMoved && bi > 0) continue;
                    if (!posMoved) bt.positions.clear();
                    if (!rotMoved) bt.rotations.clear();
                    if (!sclMoved) bt.scales.clear();
                    if (bt.positions.empty() && bt.rotations.empty() && bt.scales.empty())
                        bt.positions.push_back({ 0.0f, rest.restPosition });
                    clip.tracks.push_back(std::move(bt));
                }

                // Error-bounded compression (2 mm end-effector tolerance).
                (void)anim::compressAnimClip(clip, skel, 0.002f);

                std::string assetPath = matchedSkins.size() > 1
                    ? std::format("{}#anim{}_skin{}", file, ai, matchedSkins[mi])
                    : std::format("{}#anim{}", file, ai);
                if (!saveClipsDir.empty())
                {
                    const std::string diskPath = makeUniqueAnimPath(saveClipsDir, clip.name);
                    if (anim::saveAnimClipFile(diskPath, clip))
                    {
                        out.savedAnimPaths.push_back(diskPath);
                        if (!m_contentRoot.empty() && diskPath.starts_with(m_contentRoot))
                            assetPath = diskPath.substr(m_contentRoot.size());
                        else
                            assetPath = diskPath;
                    }
                }
                const u64 cid = addAnimClip(assetPath, std::move(clip));
                if (cid) { out.animClips.push_back(cid); out.clipSkeletons.push_back(rec.skeletonId); }
            }
        }

        u32 sceneIndex = 0;
        const auto& scenesArr = g["scenes"].asArray();
        if (g.contains("scene")) (void)jsonIndex(g["scene"], scenesArr.size(), sceneIndex);
        if (sceneIndex < scenesArr.size() && scenesArr[sceneIndex].isObject())
        {
            for (const JsonValue& r : scenesArr[sceneIndex]["nodes"].asArray())
            {
                u32 ri = 0;
                if (jsonIndex(r, nodes.size(), ri)) out.roots.push_back(ri);
            }
        }
        else
        {
            for (u32 i = 0; i < nodes.size(); ++i) if (!isChild[i]) out.roots.push_back(i);
        }

        out.ok = true;
        ACH_LOG_INFO("Assets", "Imported '{}': {} meshes, {} materials, {} textures, {} skins, {} clips, {} nodes.",
            file, out.meshCount, out.materialCount, out.textureCount, out.skeletons.size(), out.animClips.size(), out.nodes.size());
        return out;
    }
}

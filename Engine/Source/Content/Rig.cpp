#include <Acheron/Content/Rig.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Fur.h>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <unordered_map>

namespace acheron::content
{
    namespace
    {
        constexpr usize kMostPoints = 4'000'000;

        // ---- text ---------------------------------------------------------------------------------------------------
        constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

        std::string toBase64(const u8* d, usize n)
        {
            std::string s;
            s.reserve((n + 2) / 3 * 4);
            for (usize i = 0; i < n; i += 3)
            {
                const u32 v = u32{ d[i] } << 16 | (i + 1 < n ? u32{ d[i + 1] } << 8 : 0u) | (i + 2 < n ? u32{ d[i + 2] } : 0u);
                s += kDigits[v >> 18];
                s += kDigits[v >> 12 & 63];
                s += i + 1 < n ? kDigits[v >> 6 & 63] : '=';
                s += i + 2 < n ? kDigits[v & 63] : '=';
            }
            return s;
        }

        std::optional<std::vector<u8>> fromBase64(std::string_view s)
        {
            std::vector<u8> out;
            out.reserve(s.size() / 4 * 3);
            u32 v = 0, bits = 0;
            for (const char c : s)
            {
                if (c == '=') break;
                const char* at = std::char_traits<char>::find(kDigits, 64, c);
                if (!at) return std::nullopt;
                v = v << 6 | static_cast<u32>(at - kDigits);
                if ((bits += 6) >= 8) { bits -= 8; out.push_back(static_cast<u8>(v >> bits)); }
            }
            return out;
        }

        JsonValue vec(const Vec3& v) { return JsonValue(JsonValue::Array{ v.x, v.y, v.z }); }
        Vec3 vec(const JsonValue& j)
        {
            Vec3 v{ j[usize{ 0 }].asFloat(), j[usize{ 1 }].asFloat(), j[usize{ 2 }].asFloat() };
            for (int k = 0; k < 3; ++k) if (!std::isfinite(v[k])) v[k] = 0.0f;
            return v;
        }

        // ---- places ---------------------------------------------------------------------------------------------------
        struct Cell
        {
            i32 x, y, z;
            bool operator==(const Cell&) const = default;
        };
        struct CellHash
        {
            usize operator()(const Cell& c) const noexcept
            {
                return static_cast<usize>((static_cast<u64>(static_cast<u32>(c.x)) * 73856093ull) ^ (static_cast<u64>(static_cast<u32>(c.y)) * 19349663ull) ^ (static_cast<u64>(static_cast<u32>(c.z)) * 83492791ull));
            }
        };
        Cell cellOf(const Vec3& p, f32 size) { return { static_cast<i32>(std::floor(p.x / size)), static_cast<i32>(std::floor(p.y / size)), static_cast<i32>(std::floor(p.z / size)) }; }

        // Points that are the same up to rounding, whatever side of a cell's edge they fall on.
        class PlaceIndex
        {
        public:
            static constexpr f32 kSame = 1e-5f;

            void reserve(usize n) { m_cells.reserve(n); }
            u32 add(const Vec3& p)
            {
                if (const u32 there = find(p, kSame); there != ~0u) return there;
                const u32 id = static_cast<u32>(m_at.size());
                m_at.push_back(p);
                m_next.push_back(~0u);
                auto [it, fresh] = m_cells.try_emplace(cellOf(p, kCell), id);
                if (!fresh) { m_next[id] = it->second; it->second = id; }
                return id;
            }
            u32 find(const Vec3& p, f32 within) const  // within: up to a cell
            {
                const Cell lo = cellOf(p - Vec3{ within, within, within }, kCell), hi = cellOf(p + Vec3{ within, within, within }, kCell);
                u32 best = ~0u;
                f32 least = within * within;
                for (i32 x = lo.x; x <= hi.x; ++x)
                    for (i32 y = lo.y; y <= hi.y; ++y)
                        for (i32 z = lo.z; z <= hi.z; ++z)
                            if (const auto it = m_cells.find({ x, y, z }); it != m_cells.end())
                                for (u32 k = it->second; k != ~0u; k = m_next[k])
                                    if (const f32 d = (m_at[k] - p).lengthSq(); d <= least) { least = d; best = k; }
                return best;
            }
            const std::vector<Vec3>& at() const { return m_at; }

        private:
            static constexpr f32 kCell = 2e-3f;
            std::unordered_map<Cell, u32, CellHash> m_cells;
            std::vector<Vec3> m_at;
            std::vector<u32> m_next;
        };

        // ---- triangles by cell ------------------------------------------------------------------------------------------
        class TriangleGrid
        {
        public:
            TriangleGrid(std::span<const Vertex> vertices, std::span<const u32> indices) : m_vertices(vertices), m_indices(indices)
            {
                f64 edges = 0.0;
                const usize n = indices.size() / 3;
                for (usize t = 0; t < n; ++t) edges += (at(t, 1) - at(t, 0)).length();
                m_size = std::clamp(n ? static_cast<f32>(edges / static_cast<f64>(n)) * 2.0f : 1.0f, 0.004f, 1000.0f);
                for (const Vertex& v : vertices) { m_box.expand(v.position); }
                const Vec3 e = m_box.max - m_box.min;
                m_size = (std::max)(m_size, (std::max)({ e.x, e.y, e.z }) / 256.0f);  // no triangle covers more cells than that
                for (usize t = 0; t < n; ++t)
                {
                    AABB b{};
                    for (u32 k = 0; k < 3; ++k) b.expand(at(t, k));
                    const Cell lo = cellOf(b.min, m_size), hi = cellOf(b.max, m_size);
                    for (i32 x = lo.x; x <= hi.x; ++x) for (i32 y = lo.y; y <= hi.y; ++y) for (i32 z = lo.z; z <= hi.z; ++z) m_cells[{ x, y, z }].push_back(static_cast<u32>(t));
                }
            }

            // Does the way from a to b go through a triangle?
            bool crosses(const Vec3& a, const Vec3& b) const
            {
                bool hit = false;
                each(Vec3::min(a, b), Vec3::max(a, b), [&](u32 t) {
                    const Vec3 p0 = at(t, 0), e1 = at(t, 1) - p0, e2 = at(t, 2) - p0, d = b - a, q = Vec3::cross(d, e2);
                    const f32 det = Vec3::dot(e1, q);
                    if (std::abs(det) < 1e-14f) return false;
                    const Vec3 s = a - p0, r = Vec3::cross(s, e1);
                    const f32 u = Vec3::dot(s, q) / det, v = Vec3::dot(d, r) / det, k = Vec3::dot(e2, r) / det;
                    hit = u >= -1e-4f && v >= -1e-4f && u + v <= 1.0002f && k >= 0.0f && k <= 1.0f;
                    return hit;
                });
                return hit;
            }

            // The nearest triangle within reach, and where on it.
            u32 nearest(const Vec3& p, f32 reach, Vec3& where) const
            {
                u32 best = ~0u;
                f32 least = reach * reach;
                const Vec3 r{ reach, reach, reach };
                each(p - r, p + r, [&](u32 t) {
                    Vec3 w{};
                    const f32 d = (onTriangle(p, at(t, 0), at(t, 1), at(t, 2), w) - p).lengthSq();
                    if (d < least) { least = d; best = t; where = w; }
                    return false;
                });
                return best;
            }

        private:
            Vec3 at(usize t, u32 k) const { return m_vertices[m_indices[t * 3 + k]].position; }

            template <typename Fn>
            void each(Vec3 lo, Vec3 hi, Fn&& fn) const
            {
                for (int k = 0; k < 3; ++k) { lo[k] = (std::max)(lo[k], m_box.min[k]); hi[k] = (std::min)(hi[k], m_box.max[k]); if (lo[k] > hi[k]) return; }
                const Cell a = cellOf(lo, m_size), b = cellOf(hi, m_size);
                for (i32 x = a.x; x <= b.x; ++x) for (i32 y = a.y; y <= b.y; ++y) for (i32 z = a.z; z <= b.z; ++z)
                    if (const auto it = m_cells.find({ x, y, z }); it != m_cells.end())
                        for (const u32 t : it->second) if (fn(t)) return;
            }

            // Ericson, Real-Time Collision Detection, 5.1.5. w: how much of each corner.
            static Vec3 onTriangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c, Vec3& w)
            {
                const Vec3 ab = b - a, ac = c - a, ap = p - a;
                const f32 d1 = Vec3::dot(ab, ap), d2 = Vec3::dot(ac, ap);
                if (d1 <= 0.0f && d2 <= 0.0f) { w = { 1, 0, 0 }; return a; }
                const Vec3 bp = p - b;
                const f32 d3 = Vec3::dot(ab, bp), d4 = Vec3::dot(ac, bp);
                if (d3 >= 0.0f && d4 <= d3) { w = { 0, 1, 0 }; return b; }
                const f32 vc = d1 * d4 - d3 * d2;
                if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) { const f32 v = d1 / (d1 - d3); w = { 1 - v, v, 0 }; return a + ab * v; }
                const Vec3 cp = p - c;
                const f32 d5 = Vec3::dot(ab, cp), d6 = Vec3::dot(ac, cp);
                if (d6 >= 0.0f && d5 <= d6) { w = { 0, 0, 1 }; return c; }
                const f32 vb = d5 * d2 - d1 * d6;
                if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) { const f32 v = d2 / (d2 - d6); w = { 1 - v, 0, v }; return a + ac * v; }
                const f32 va = d3 * d6 - d5 * d4;
                if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f) { const f32 v = (d4 - d3) / ((d4 - d3) + (d5 - d6)); w = { 0, 1 - v, v }; return b + (c - b) * v; }
                const f32 sum = va + vb + vc;
                if (!(sum > 0.0f)) { w = { 1, 0, 0 }; return a; }  // no area
                w = { va / sum, vb / sum, vc / sum };
                return a * w.x + b * w.y + c * w.z;
            }

            std::span<const Vertex> m_vertices;
            std::span<const u32> m_indices;
            std::unordered_map<Cell, std::vector<u32>, CellHash> m_cells;
            AABB m_box{};
            f32 m_size{ 1.0f };
        };

        // ---- one place's weights --------------------------------------------------------------------------------------
        struct Mix
        {
            std::vector<std::pair<u32, f32>> of;

            void add(u32 bone, f32 w)
            {
                if (!(w > 0.0f)) return;
                for (auto& [b, x] : of) if (b == bone) { x += w; return; }
                of.emplace_back(bone, w);
            }
            void add(const SkinWeight& s, f32 much) { for (u32 k = 0; k < 4; ++k) add(s.joints[k], s.weights[k] * much); }
            f32 weight(u32 bone) const { for (const auto& [b, x] : of) if (b == bone) return x; return 0.0f; }
            // The four biggest, 1 together. `keep` is among them whenever it has any.
            SkinWeight packed(u32 keep = ~0u)
            {
                std::sort(of.begin(), of.end(), [&](const auto& a, const auto& b) {
                    if ((a.first == keep) != (b.first == keep)) return a.first == keep;
                    return a.second != b.second ? a.second > b.second : a.first < b.first; });
                SkinWeight s{};
                f32 sum = 0.0f, others = 0.0f, kept = 0.0f;
                const usize n = (std::min<usize>)(of.size(), 4);
                for (usize k = 0; k < of.size(); ++k) if (of[k].first != keep) others += of[k].second; else kept = of[k].second;
                f32 left = 0.0f;
                for (usize k = 0; k < n; ++k) if (of[k].first != keep) left += of[k].second;
                s.weights[0] = 0.0f;
                for (usize k = 0; k < n; ++k)
                {
                    s.joints[k]  = of[k].first;
                    s.weights[k] = of[k].first == keep || left <= 0.0f ? of[k].second : of[k].second * others / left;  // what falls off goes to the others, not to `keep`
                    sum += s.weights[k];
                }
                (void)kept;
                if (!(sum > 0.0f)) { s.weights[0] = 1.0f; return s; }
                for (f32& w : s.weights) w /= sum;
                std::pair<f32, u32> order[4];
                for (u32 k = 0; k < 4; ++k) order[k] = { s.weights[k], s.joints[k] };
                std::sort(std::begin(order), std::end(order), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
                for (u32 k = 0; k < 4; ++k) { s.weights[k] = order[k].first; s.joints[k] = order[k].first > 0.0f ? order[k].second : 0u; }
                return s;
            }
        };

        std::string lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }

        std::vector<Vec3> restPlaces(const SkeletonAsset& s)
        {
            std::vector<Vec3> at(s.bones.size());
            for (usize i = 0; i < at.size(); ++i) at[i] = s.bones[i].inverseBindMatrix.inverse().getTranslation();
            return at;
        }
    }

    std::string otherSide(const std::string& name)
    {
        const std::string low = lower(name);
        for (const auto& [a, b] : { std::pair{ "left", "right" }, std::pair{ "right", "left" } })
            if (const usize at = low.find(a); at != std::string::npos)
            {
                std::string to = b;
                const usize n = std::strlen(a);
                if (std::isupper(static_cast<unsigned char>(name[at]))) to[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(to[0])));
                if (std::isupper(static_cast<unsigned char>(name[at + 1]))) for (char& c : to) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                return name.substr(0, at) + to + name.substr(at + n);
            }
        // A letter of its own: "HandL", "L_Hand", "hand.l", "thumb_l_01".
        const auto swapped = [&](usize i) {
            std::string s = name;
            const char c = name[i];
            s[i] = c == 'L' ? 'R' : c == 'R' ? 'L' : c == 'l' ? 'r' : 'l';
            return s;
        };
        const auto side = [](char c) { return c == 'L' || c == 'R' || c == 'l' || c == 'r'; };
        const auto letter = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
        for (usize i = 0; i < name.size(); ++i)
            if (side(name[i]) && (i == 0 || !letter(name[i - 1])) && (i + 1 == name.size() || !letter(name[i + 1]))) return swapped(i);
        usize end = name.size();
        while (end > 0 && (std::isdigit(static_cast<unsigned char>(name[end - 1])) || name[end - 1] == '_')) --end;
        if (end > 1 && (name[end - 1] == 'L' || name[end - 1] == 'R') && std::islower(static_cast<unsigned char>(name[end - 2]))) return swapped(end - 1);
        return {};
    }

    // ---- the asset ----------------------------------------------------------------------------------------------------
    const RigSocket* RigAsset::socket(std::string_view n) const noexcept { for (const RigSocket& s : sockets) if (s.name == n) return &s; return nullptr; }
    const RigBody* RigAsset::body(std::string_view bone) const noexcept { for (const RigBody& b : bodies) if (b.bone == bone) return &b; return nullptr; }
    const RigGroup* RigAsset::group(std::string_view n) const noexcept { for (const RigGroup& g : groups) if (g.name == n) return &g; return nullptr; }

    JsonValue writeRig(const RigAsset& rig, bool withWeights)
    {
        JsonValue::Object o;
        o["format"]   = "AcheronRig";
        o["version"]  = 1;
        o["name"]     = rig.name;
        o["skeleton"] = rig.skeleton;
        JsonValue::Array sockets, bodies, groups, weights;
        for (const RigSocket& s : rig.sockets)
        {
            JsonValue::Object x;
            x["name"] = s.name; x["bone"] = s.bone; x["position"] = vec(s.position); x["rotation"] = vec(s.rotation);
            sockets.emplace_back(std::move(x));
        }
        for (const RigBody& b : rig.bodies)
        {
            JsonValue::Object x;
            x["bone"] = b.bone; x["from"] = vec(b.from); x["to"] = vec(b.to); x["radius"] = b.radius;
            bodies.emplace_back(std::move(x));
        }
        for (const RigGroup& g : rig.groups)
        {
            JsonValue::Object x;
            JsonValue::Array bones;
            for (const std::string& b : g.bones) bones.emplace_back(b);
            x["name"] = g.name; x["bones"] = JsonValue(std::move(bones));
            groups.emplace_back(std::move(x));
        }
        JsonValue::Array chains;
        for (const RigChain& c : rig.chains)
        {
            JsonValue::Object x;
            x["bone"] = c.bone; x["length"] = static_cast<f64>(c.length);
            chains.emplace_back(std::move(x));
        }
        JsonValue::Array joints;
        for (const RigJoint& c : rig.joints)
        {
            JsonValue::Object x;
            x["bone"] = c.bone; x["range"] = vec(c.range);
            joints.emplace_back(std::move(x));
        }
        if (withWeights)
            for (const RigWeights& w : rig.weights)
            {
                if (w.points.empty()) continue;
                JsonValue::Object x;
                JsonValue::Array bones;
                for (const std::string& b : w.bones) bones.emplace_back(b);
                std::vector<u8> bytes(w.points.size() * 28);
                for (usize i = 0; i < w.points.size(); ++i)
                {
                    const RigWeights::Point& p = w.points[i];
                    std::memcpy(&bytes[i * 28], &p.position, 12);
                    std::memcpy(&bytes[i * 28 + 12], p.bone, 8);
                    std::memcpy(&bytes[i * 28 + 20], p.weight, 8);
                }
                x["mesh"] = w.mesh; x["bones"] = JsonValue(std::move(bones)); x["points"] = toBase64(bytes.data(), bytes.size());
                weights.emplace_back(std::move(x));
            }
        o["sockets"] = JsonValue(std::move(sockets));
        o["bodies"]  = JsonValue(std::move(bodies));
        o["groups"]  = JsonValue(std::move(groups));
        o["weights"] = JsonValue(std::move(weights));
        if (!rig.chains.empty()) o["chains"] = JsonValue(std::move(chains));
        if (!rig.joints.empty()) o["joints"] = JsonValue(std::move(joints));
        return JsonValue(std::move(o));
    }

    std::optional<RigAsset> readRig(const JsonValue& j, std::string* error)
    {
        const auto no = [&](std::string why) { if (error) *error = std::move(why); return std::nullopt; };
        if (j["format"].asString() != "AcheronRig") return no("this is not a rig");
        if (j["version"].asInt() != 1) return no(std::format("version {} is not known", j["version"].asInt()));
        RigAsset r;
        r.name     = j["name"].asString();
        r.skeleton = j["skeleton"].asString();
        if (r.skeleton.empty()) return no("it names no skeleton");
        for (const JsonValue& x : j["sockets"].asArray())
        {
            RigSocket s{ x["name"].asString(), x["bone"].asString(), vec(x["position"]), vec(x["rotation"]) };
            if (s.name.empty() || s.bone.empty() || r.socket(s.name)) return no(std::format("socket '{}' is there twice or has no name or bone", s.name));
            r.sockets.push_back(std::move(s));
        }
        for (const JsonValue& x : j["bodies"].asArray())
        {
            RigBody b{ x["bone"].asString(), vec(x["from"]), vec(x["to"]), x["radius"].asFloat() };
            if (b.bone.empty() || r.body(b.bone) || !(b.radius >= 0.0f) || !std::isfinite(b.radius)) return no(std::format("the body of '{}' is there twice or not a capsule", b.bone));
            r.bodies.push_back(std::move(b));
        }
        for (const JsonValue& x : j["groups"].asArray())
        {
            RigGroup g{ x["name"].asString(), {} };
            for (const JsonValue& b : x["bones"].asArray()) if (!b.asString().empty()) g.bones.push_back(b.asString());
            if (g.name.empty() || r.group(g.name)) return no(std::format("group '{}' is there twice or has no name", g.name));
            r.groups.push_back(std::move(g));
        }
        for (const JsonValue& x : j["chains"].asArray())
        {
            const std::string bone = x["bone"].asString();
            const f32 length = x["length"].asFloat();
            if (bone.empty() || !(length >= 2.0f && length <= 64.0f) || std::any_of(r.chains.begin(), r.chains.end(), [&](const RigChain& c) { return c.bone == bone; })) return no(std::format("the handle of '{}' is there twice or has no length", bone));
            r.chains.push_back({ bone, static_cast<u32>(length) });
        }
        for (const JsonValue& x : j["joints"].asArray())
        {
            const RigJoint c{ x["bone"].asString(), vec(x["range"]) };
            const bool fine = std::isfinite(c.range.x) && std::isfinite(c.range.y) && std::isfinite(c.range.z);
            if (c.bone.empty() || !fine || std::any_of(r.joints.begin(), r.joints.end(), [&](const RigJoint& o) { return o.bone == c.bone; })) return no(std::format("the joint of '{}' is there twice or has no range", c.bone));
            r.joints.push_back(c);
        }
        for (const JsonValue& x : j["weights"].asArray())
        {
            RigWeights w;
            w.mesh = x["mesh"].asString();
            for (const JsonValue& b : x["bones"].asArray()) w.bones.push_back(b.asString());
            const auto bytes = fromBase64(x["points"].asString());
            if (w.mesh.empty() || !bytes || bytes->size() % 28 != 0 || bytes->size() / 28 > kMostPoints) return no(std::format("the weights of '{}' are damaged", w.mesh));
            w.points.resize(bytes->size() / 28);
            for (usize i = 0; i < w.points.size(); ++i)
            {
                RigWeights::Point& p = w.points[i];
                std::memcpy(&p.position, &(*bytes)[i * 28], 12);
                std::memcpy(p.bone, &(*bytes)[i * 28 + 12], 8);
                std::memcpy(p.weight, &(*bytes)[i * 28 + 20], 8);
                u32 sum = 0;
                for (u32 k = 0; k < 4; ++k) { sum += p.weight[k]; if (p.weight[k] && p.bone[k] >= w.bones.size()) return no(std::format("the weights of '{}' name a bone that is not listed", w.mesh)); }
                for (int k = 0; k < 3; ++k) if (!(std::abs(p.position[k]) < 1e5f)) return no(std::format("the weights of '{}' are damaged", w.mesh));
                if (sum == 0) return no(std::format("the weights of '{}' are damaged", w.mesh));
            }
            r.weights.push_back(std::move(w));
        }
        return r;
    }

    u64 loadRigFile(AssetDatabase& assets, const std::string& path)
    {
        std::ifstream f(assets.contentRoot() + path, std::ios::binary);
        const std::string text{ std::istreambuf_iterator<char>(f), {} };
        auto json = JsonValue::parse(text);
        std::string why = "it is not JSON";
        auto rig = json ? readRig(*json, &why) : std::nullopt;
        if (!rig)
        {
            ACH_LOG_WARN("Rig", "{} is left out: {}", path, why);
            return 0;
        }
        rig->path = path;
        return assets.setRig(std::move(*rig));
    }

    bool saveRigFile(AssetDatabase& assets, u64 skeleton)
    {
        const RigAsset* r = assets.rig(skeleton);
        if (!r) return false;
        const std::filesystem::path file = assets.contentRoot() + r->path;
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        // Next to it first: a full disk must not cost the old one.
        std::filesystem::path fresh = file;
        fresh += ".new";
        {
            std::ofstream f(fresh, std::ios::binary | std::ios::trunc);
            f << json::write(writeRig(*r), true);
            if (!f.good()) return false;
        }
        std::filesystem::rename(fresh, file, ec);
        return !ec;
    }

    RigPlace findPlace(const SkeletonAsset& skeleton, const RigAsset* rig, std::string_view name)
    {
        if (const RigSocket* s = rig ? rig->socket(name) : nullptr)
            return { skeleton.findBone(s->bone), Mat4::trs(s->position, Quat::fromEulerDegrees(s->rotation), { 1, 1, 1 }) };
        return { skeleton.findBone(name), Mat4::identity() };
    }

    const std::vector<world::BodyCapsule>& bodiesOf(const AssetDatabase& assets, const MeshAsset& mesh, u64 skeletonId, f32 inside)
    {
        struct Entry { u64 mesh{ ~0ull }, rig{ ~0ull }; std::vector<world::BodyCapsule> capsules; };
        struct Hash { usize operator()(const std::pair<u64, u32>& k) const noexcept { return static_cast<usize>(k.first ^ k.second * 0x9E3779B97F4A7C15ull); } };
        static std::mutex mutex;
        static std::unordered_map<std::pair<u64, u32>, Entry, Hash> cache;  // its nodes stay where they are
        const SkeletonAsset* skeleton = assets.skeleton(skeletonId);
        const RigAsset* rig = skeleton ? assets.rig(skeletonId) : nullptr;
        const std::lock_guard lock(mutex);
        Entry& e = cache[{ mesh.id, std::bit_cast<u32>(inside) }];
        if (e.mesh == mesh.revision && e.rig == (rig ? rig->revision : 0)) return e.capsules;
        e.mesh     = mesh.revision;
        e.rig      = rig ? rig->revision : 0;
        e.capsules = world::bodyCapsules(mesh.cpuVertices, mesh.cpuSkinWeights, inside);
        if (!rig || rig->bodies.empty()) return e.capsules;
        for (const RigBody& b : rig->bodies)
        {
            const i32 joint = skeleton->findBone(b.bone);
            if (joint < 0 || std::none_of(mesh.jointBounds.begin(), mesh.jointBounds.end(), [&](const auto& x) { return x.first == static_cast<u32>(joint); })) continue;  // the eyes have no legs
            std::erase_if(e.capsules, [&](const world::BodyCapsule& c) { return c.joint == static_cast<u32>(joint); });
            if (b.radius <= 0.0f) continue;
            const Mat4 rest = skeleton->bones[static_cast<usize>(joint)].inverseBindMatrix.inverse();
            e.capsules.push_back({ static_cast<u32>(joint), rest.transformPoint(b.from), rest.transformPoint(b.to), b.radius });
        }
        std::stable_sort(e.capsules.begin(), e.capsules.end(), [](const world::BodyCapsule& a, const world::BodyCapsule& b) { return a.radius > b.radius; });
        return e.capsules;
    }

    // ---- skin weights -----------------------------------------------------------------------------------------------
    WeightSurface weightSurface(std::span<const Vertex> vertices, std::span<const u32> indices)
    {
        WeightSurface s;
        PlaceIndex index;
        index.reserve(vertices.size());
        s.placeOf.resize(vertices.size());
        for (usize i = 0; i < vertices.size(); ++i)
        {
            s.placeOf[i] = index.add(vertices[i].position);
            if (s.placeOf[i] == s.vertex.size()) s.vertex.push_back(static_cast<u32>(i));
        }
        s.place = index.at();
        std::vector<std::pair<u32, u32>> edges;
        edges.reserve(indices.size() * 2);
        for (usize t = 0; t + 2 < indices.size(); t += 3)
            for (u32 k = 0; k < 3; ++k)
            {
                const u32 a = s.placeOf[indices[t + k]], b = s.placeOf[indices[t + (k + 1) % 3]];
                if (a != b) { edges.emplace_back(a, b); edges.emplace_back(b, a); }
            }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        s.firstNeighbour.assign(s.place.size() + 1, 0);
        for (const auto& [a, b] : edges) { ++s.firstNeighbour[a + 1]; s.neighbour.push_back(b); }
        for (usize i = 0; i < s.place.size(); ++i) s.firstNeighbour[i + 1] += s.firstNeighbour[i];
        s.mirror.resize(s.place.size());
        for (usize i = 0; i < s.place.size(); ++i) s.mirror[i] = index.find({ -s.place[i].x, s.place[i].y, s.place[i].z }, 1e-3f);
        return s;
    }

    std::vector<i32> mirrorBones(const SkeletonAsset& skeleton)
    {
        const std::vector<Vec3> at = restPlaces(skeleton);
        f32 size = 0.0f;
        for (const Vec3& p : at) size = (std::max)({ size, std::abs(p.x), std::abs(p.y), std::abs(p.z) });
        std::vector<i32> out(at.size());
        for (usize i = 0; i < at.size(); ++i)
        {
            out[i] = static_cast<i32>(i);
            if (const std::string other = otherSide(skeleton.bones[i].name); !other.empty())
                if (const i32 b = skeleton.findBone(other); b >= 0) { out[i] = b; continue; }
            if (std::abs(at[i].x) < size * 0.005f) continue;  // in the middle
            f32 least = size * 0.02f;
            for (usize k = 0; k < at.size(); ++k)
                if (const f32 d = (at[k] - Vec3{ -at[i].x, at[i].y, at[i].z }).length(); d < least) { least = d; out[i] = static_cast<i32>(k); }
        }
        return out;
    }

    bool brushWeights(const WeightSurface& s, const SkeletonAsset& skeleton, std::span<const i32> mirror, std::span<const Vec3> pose,
                      const Vec3& at, const WeightBrush& brush, std::span<SkinWeight> weights)
    {
        const usize bones = skeleton.bones.size();
        if (pose.size() != s.placeOf.size() || weights.size() != s.placeOf.size() || !(brush.radius > 0.0f)) return false;
        const bool towards = !brush.towards.empty();
        if (towards && brush.towards.size() != weights.size()) return false;
        if (!towards && !brush.smooth && (brush.bone < 0 || static_cast<usize>(brush.bone) >= bones)) return false;
        std::vector<std::pair<u32, SkinWeight>> done;
        const u32 bone = static_cast<u32>((std::max)(brush.bone, 0));
        for (u32 p = 0; p < s.place.size(); ++p)
        {
            const f32 far2 = (pose[s.vertex[p]] - at).lengthSq() / (brush.radius * brush.radius);
            if (far2 >= 1.0f) continue;
            const f32 k = std::clamp((1.0f - far2) * (1.0f - far2) * brush.strength, 0.0f, 1.0f);
            const SkinWeight& now = weights[s.vertex[p]];
            Mix mix;
            if (towards)
            {
                const SkinWeight& to = brush.towards[s.vertex[p]];
                if (std::memcmp(&to, &now, sizeof(SkinWeight)) == 0) continue;
                // Rounding keeps a mix of two from ever getting there: the last bit goes in one step.
                f32 apart = 0.0f;
                Mix a, b;
                a.add(now, 1.0f);
                b.add(to, 1.0f);
                for (const auto& [j, w] : a.of) apart = (std::max)(apart, std::abs(w - b.weight(j)));
                for (const auto& [j, w] : b.of) apart = (std::max)(apart, std::abs(w - a.weight(j)));
                if (apart < 0.01f) { done.emplace_back(p, to); continue; }
                mix.add(now, 1.0f - k);
                mix.add(to, k);
                done.emplace_back(p, mix.packed());
                continue;
            }
            if (brush.smooth)
            {
                const u32 first = s.firstNeighbour[p], n = s.firstNeighbour[p + 1] - first;
                if (n == 0) continue;
                mix.add(now, 1.0f - k);
                for (u32 i = 0; i < n; ++i) mix.add(weights[s.vertex[s.neighbour[first + i]]], k / static_cast<f32>(n));
                done.emplace_back(p, mix.packed());
                continue;
            }
            Mix old;
            old.add(now, 1.0f);
            const f32 had = old.weight(bone), wants = std::clamp(had + (std::clamp(brush.value, 0.0f, 1.0f) - had) * k, 0.0f, 1.0f);
            if (std::abs(wants - had) < 1e-6f) continue;
            f32 others = 0.0f;
            for (const auto& [b, w] : old.of) if (b != bone) others += w;
            mix.add(bone, wants);
            if (others > 1e-5f) { for (const auto& [b, w] : old.of) if (b != bone) mix.add(b, w * (1.0f - wants) / others); }
            else
            {
                // Nobody else moves it: the neighbours know who else could, or else the bone above.
                Mix around;
                for (u32 i = s.firstNeighbour[p]; i < s.firstNeighbour[p + 1]; ++i) around.add(weights[s.vertex[s.neighbour[i]]], 1.0f);
                f32 sum = 0.0f;
                for (const auto& [b, w] : around.of) if (b != bone) sum += w;
                if (sum > 1e-5f) { for (const auto& [b, w] : around.of) if (b != bone) mix.add(b, w * (1.0f - wants) / sum); }
                else if (const i32 up = skeleton.bones[bone].parentIndex; up >= 0) mix.add(static_cast<u32>(up), 1.0f - wants);
                else continue;
            }
            done.emplace_back(p, mix.packed(bone));
        }
        if (done.empty()) return false;
        if (brush.mirrored && mirror.size() == bones)
            for (usize i = 0, n = done.size(); i < n; ++i)
            {
                const u32 other = s.mirror[done[i].first];
                if (other == ~0u || other == done[i].first) continue;
                SkinWeight w = done[i].second;
                for (u32 k = 0; k < 4; ++k) if (w.joints[k] < bones) w.joints[k] = static_cast<u32>(mirror[w.joints[k]]);
                if (std::none_of(done.begin(), done.begin() + static_cast<std::ptrdiff_t>(n), [&](const auto& d) { return d.first == other; })) done.emplace_back(other, w);
            }
        std::vector<u32> which(s.place.size(), ~0u);
        for (u32 i = 0; i < done.size(); ++i) which[done[i].first] = i;
        for (usize i = 0; i < weights.size(); ++i) if (const u32 d = which[s.placeOf[i]]; d != ~0u) weights[i] = done[d].second;
        return true;
    }

    u32 copyWeights(std::span<const Vertex> fromVertices, std::span<const u32> fromIndices, std::span<const SkinWeight> from,
                    std::span<const Vertex> vertices, std::span<SkinWeight> weights, f32 reach)
    {
        if (from.size() != fromVertices.size() || weights.size() != vertices.size() || fromIndices.size() < 3) return 0;
        const TriangleGrid grid(fromVertices, fromIndices);
        PlaceIndex index;
        index.reserve(vertices.size());
        std::vector<std::optional<SkinWeight>> found;
        u32 changed = 0;
        for (usize i = 0; i < vertices.size(); ++i)
        {
            const u32 p = index.add(vertices[i].position);
            if (p == found.size())
            {
                found.emplace_back();
                Vec3 w{};
                u32 t = ~0u;
                for (f32 r = (std::min)(0.02f, reach); t == ~0u; r = (std::min)(r * 3.0f, reach)) { t = grid.nearest(vertices[i].position, r, w); if (r >= reach) break; }
                if (t != ~0u)
                {
                    Mix mix;
                    Vec3 at{};
                    for (u32 k = 0; k < 3; ++k) at += fromVertices[fromIndices[t * 3 + k]].position * w[static_cast<int>(k)];
                    const f32 x = std::clamp(((at - vertices[i].position).length() / reach - 0.5f) * 2.0f, 0.0f, 1.0f), keep = x * x * (3.0f - 2.0f * x);
                    for (u32 k = 0; k < 3; ++k) mix.add(from[fromIndices[t * 3 + k]], w[static_cast<int>(k)] * (1.0f - keep));
                    mix.add(weights[i], keep);
                    found.back() = mix.packed();
                    ++changed;
                }
            }
            if (found[p]) weights[i] = *found[p];
        }
        return changed;
    }

    RigWeights weightDifference(const std::string& mesh, const SkeletonAsset& skeleton, std::span<const Vertex> vertices,
                                std::span<const SkinWeight> made, std::span<const SkinWeight> now)
    {
        RigWeights out;
        out.mesh = mesh;
        if (made.size() != vertices.size() || now.size() != vertices.size()) return out;
        std::vector<i32> listed(skeleton.bones.size(), -1);
        PlaceIndex index;
        for (usize i = 0; i < vertices.size(); ++i)
        {
            if (std::memcmp(&made[i], &now[i], sizeof(SkinWeight)) == 0) continue;
            if (index.add(vertices[i].position) < out.points.size()) continue;
            RigWeights::Point p{};
            p.position = vertices[i].position;
            u32 sum = 0;
            for (u32 k = 0; k < 4; ++k)
            {
                const u32 b = now[i].joints[k];
                p.weight[k] = static_cast<u16>(std::clamp(now[i].weights[k], 0.0f, 1.0f) * 65535.0f + 0.5f);
                if (p.weight[k] == 0 || b >= skeleton.bones.size()) { p.weight[k] = 0; continue; }
                if (listed[b] < 0) { listed[b] = static_cast<i32>(out.bones.size()); out.bones.push_back(skeleton.bones[b].name); }
                p.bone[k] = static_cast<u16>(listed[b]);
                sum += p.weight[k];
            }
            if (sum == 0) { if (skeleton.bones.empty()) continue; if (listed[0] < 0) { listed[0] = static_cast<i32>(out.bones.size()); out.bones.push_back(skeleton.bones[0].name); } p.bone[0] = static_cast<u16>(listed[0]); p.weight[0] = 65535; }
            out.points.push_back(p);
        }
        return out;
    }

    u32 applyWeights(const RigWeights& points, const SkeletonAsset& skeleton, std::span<const Vertex> vertices, std::span<SkinWeight> weights)
    {
        if (weights.size() != vertices.size()) return 0;
        PlaceIndex index;
        index.reserve(points.points.size());
        std::vector<u32> pointOf;
        for (u32 i = 0; i < points.points.size(); ++i) if (index.add(points.points[i].position) == pointOf.size()) pointOf.push_back(i);
        std::vector<i32> joint(points.bones.size());
        for (usize i = 0; i < joint.size(); ++i) joint[i] = skeleton.findBone(points.bones[i]);
        std::vector<bool> met(pointOf.size(), false);
        for (usize i = 0; i < vertices.size(); ++i)
        {
            const u32 at = index.find(vertices[i].position, PlaceIndex::kSame);
            if (at == ~0u) continue;
            const RigWeights::Point& p = points.points[pointOf[at]];
            Mix mix;
            for (u32 k = 0; k < 4; ++k) if (p.weight[k] && joint[p.bone[k]] >= 0) mix.add(static_cast<u32>(joint[p.bone[k]]), static_cast<f32>(p.weight[k]) / 65535.0f);
            if (mix.of.empty()) continue;  // its bones are gone
            weights[i] = mix.packed();
            met[at]    = true;
        }
        return static_cast<u32>(std::count(met.begin(), met.end(), true));
    }

    // ---- equipment that hides the body below it -----------------------------------------------------------------------
    std::optional<MeshData> withoutCovered(const MeshAsset& body, std::span<const Garment> garments)
    {
        const std::vector<Vertex>& v = body.cpuVertices;
        const usize used = body.lods.empty() ? body.cpuIndices.size() : (std::min)(body.cpuIndices.size(), static_cast<usize>(body.lods[0].indexCount));
        const std::span<const u32> indices = std::span(body.cpuIndices).first(used);
        if (v.empty() || used < 3 || body.cpuSkinWeights.size() != v.size()) return std::nullopt;
        const WeightSurface s = weightSurface(v, indices);
        std::vector<bool> covered(s.place.size(), false), gone(s.place.size(), false);
        for (const Garment& g : garments)
        {
            if (!g.bones.empty())
                for (usize p = 0; p < s.place.size(); ++p)
                {
                    const SkinWeight& w = body.cpuSkinWeights[s.vertex[p]];
                    f32 sum = 0.0f;
                    for (u32 k = 0; k < 4; ++k) if (w.joints[k] < g.bones.size() && g.bones[w.joints[k]]) sum += w.weights[k];
                    if (sum > 0.5f) gone[p] = true;
                }
            if (!(g.depth > 0.0f) || g.indices.size() < 3) continue;
            const TriangleGrid grid(g.vertices, g.indices);
            std::vector<Vec3> normal(s.place.size());
            for (usize i = 0; i < v.size(); ++i) normal[s.placeOf[i]] += v[i].normal;
            for (usize p = 0; p < s.place.size(); ++p)
            {
                if (covered[p] || normal[p].lengthSq() < 1e-12f) continue;
                const Vec3 n = normal[p].normalized();
                // From a little inside: cloth that sits tight goes through the skin here and there.
                covered[p] = grid.crosses(s.place[p] - n * (std::min)(g.depth * 0.25f, 0.01f), s.place[p] + n * g.depth);
            }
        }
        // Two rings of covered skin stay at the edge, for a pose that shows a little more.
        for (u32 ring = 0; ring < 2; ++ring)
        {
            std::vector<bool> next = covered;
            for (usize p = 0; p < s.place.size(); ++p)
                for (u32 i = s.firstNeighbour[p]; covered[p] && next[p] && i < s.firstNeighbour[p + 1]; ++i) if (!covered[s.neighbour[i]] && !gone[s.neighbour[i]]) next[p] = false;
            covered = std::move(next);
        }
        for (usize p = 0; p < gone.size(); ++p) if (covered[p]) gone[p] = true;

        MeshData out;
        std::vector<u32> to(v.size(), ~0u);
        for (usize t = 0; t + 2 < indices.size(); t += 3)
        {
            if (gone[s.placeOf[indices[t]]] && gone[s.placeOf[indices[t + 1]]] && gone[s.placeOf[indices[t + 2]]]) continue;
            for (u32 k = 0; k < 3; ++k)
            {
                u32& n = to[indices[t + k]];
                if (n == ~0u) { n = static_cast<u32>(out.vertices.size()); out.vertices.push_back(v[indices[t + k]]); out.skinWeights.push_back(body.cpuSkinWeights[indices[t + k]]); }
                out.indices.push_back(n);
            }
        }
        if (out.indices.size() == indices.size()) return std::nullopt;
        if (out.indices.empty()) return out;  // nothing is left to see
        for (const MorphTarget& m : body.morphs)
        {
            MorphTarget& x = out.morphs.emplace_back(m);
            x.deltas.clear();
            for (MorphTarget::Delta d : m.deltas) if (d.vertex < to.size() && to[d.vertex] != ~0u) { d.vertex = to[d.vertex]; x.deltas.push_back(d); }
        }
        if (body.lods.size() > 1) makeSkinnedLods(out);
        return out;
    }
}

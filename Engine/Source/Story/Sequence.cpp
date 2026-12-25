// T16.4 — spline camera sequencer: JSON loading, centripetal Catmull-Rom sampling,
// built-in 60 s fly-over. T24.3: tracks for entities, fields, clips. See Sequence.h for the file format.
#include <Acheron/Story/Sequence.h>

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Reflect/Reflect.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <windows.h>

namespace acheron::story
{
    namespace
    {
        f32 lerp(f32 a, f32 b, f32 t) { return a + (b - a) * t; }

        // Lerp on the 24 h clock, taking the short way around midnight.
        f32 lerpHours(f32 a, f32 b, f32 t)
        {
            f32 d = std::fmod(b - a, 24.0f);
            if (d > 12.0f) d -= 24.0f;
            if (d < -12.0f) d += 24.0f;
            return std::fmod(a + d * t + 24.0f, 24.0f);
        }

        // Centripetal Catmull-Rom through p1->p2 with neighbours p0, p3. The centripetal
        // parameterisation cannot overshoot or loop, so the camera path stays inside the
        // hull of its control points (safe against terrain).
        Vec3 crPoint(const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3, f32 t)
        {
            auto kd = [](const Vec3& a, const Vec3& b) {
                return std::pow((std::max)(1e-4f, (b - a).length()), 0.5f);
            };
            const f32 t0 = 0.0f;
            const f32 t1 = t0 + kd(p0, p1);
            const f32 t2 = t1 + kd(p1, p2);
            const f32 t3 = t2 + kd(p2, p3);
            const f32 tt = t1 + (t2 - t1) * t;
            auto blend = [](f32 ta, f32 tb, f32 x, const Vec3& pa, const Vec3& pb) {
                const f32 d = tb - ta;
                if (d < 1e-6f) return pa;
                return pa + (pb - pa) * ((x - ta) / d);
            };
            const Vec3 a1 = blend(t0, t1, tt, p0, p1);
            const Vec3 a2 = blend(t1, t2, tt, p1, p2);
            const Vec3 a3 = blend(t2, t3, tt, p2, p3);
            const Vec3 b1 = blend(t0, t2, tt, a1, a2);
            const Vec3 b2 = blend(t1, t3, tt, a2, a3);
            return blend(t1, t2, tt, b1, b2);
        }

        Vec3 vec3Of(const JsonValue& a)
        {
            return { a[0].asFloat(0.0f), a[1].asFloat(0.0f), a[2].asFloat(0.0f) };
        }

        f32 timeOf(const JsonValue& key) { const f32 t = key["t"].asFloat(0.0f); return std::isfinite(t) ? std::clamp(t, 0.0f, 36000.0f) : 0.0f; }
        template <typename T>
        void byTime(std::vector<T>& v) { std::stable_sort(v.begin(), v.end(), [](const T& a, const T& b) { return a.time < b.time; }); }
    }

    bool CinematicSequence::loadJson(const std::string& path, std::string& err)
    {
        namespace fs = std::filesystem;
        fs::path p(path);
        if (!fs::exists(p))
        {
            wchar_t exeBuf[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) > 0)
                p = fs::path(exeBuf).parent_path().parent_path() / path;  // build-acheron -> repo root
        }
        std::ifstream f(p, std::ios::binary);
        if (!f) { err = std::format("cannot open '{}'", p.string()); return false; }
        std::ostringstream ss;
        ss << f.rdbuf();
        auto res = JsonValue::parse(ss.str());
        if (!res) { err = std::format("'{}': {}", p.string(), res.error()); return false; }
        if (!read(*res, err)) { err = std::format("'{}': {}", p.string(), err); return false; }
        if (keys.size() < 2) { err = std::format("'{}': need at least 2 keys", p.string()); return false; }
        return true;
    }

    bool CinematicSequence::read(const JsonValue& root, std::string& err)
    {
        if (!root.isObject()) { err = "this is not a sequence"; return false; }
        CinematicSequence next;
        if (!next.readTracks(root, err)) return false;
        std::vector<CinematicKey>& shots = next.keys;
        next.duration = std::clamp(root["duration"].asFloat(60.0f), 0.0f, 36000.0f);
        for (const JsonValue& kj : root["keys"].asArray())
        {
            CinematicKey k{};
            k.time       = timeOf(kj);
            k.cut        = kj["cut"].asBool();
            if (kj.contains("pos")) k.position = vec3Of(kj["pos"]);
            if (kj.contains("lookAt")) { k.lookAt = vec3Of(kj["lookAt"]); k.hasLookAt = true; }
            k.yaw        = kj["yaw"].asFloat(0.0f);
            k.pitch      = kj["pitch"].asFloat(0.0f);
            k.fovDegrees = kj["fov"].asFloat(60.0f);
            if (kj.contains("timeOfDay")) k.timeOfDay = kj["timeOfDay"].asFloat(-1.0f);
            if (kj.contains("focusDistance")) k.focusDistance = kj["focusDistance"].asFloat(-1.0f);
            if (kj.contains("fStop"))         k.fStop         = kj["fStop"].asFloat(-1.0f);
            if (kj.contains("focalLength"))   k.focalLengthMm = kj["focalLength"].asFloat(50.0f);
            if (k.focusDistance > 0.0f || k.fStop > 0.0f) k.hasDof = true;
            const JsonValue& w = kj["weather"];
            if (w.isObject())
            {
                next.hasWeather = true;
                // Parse as "unset" (-1) when absent; resolved by the carry-forward pass below.
                k.cloudCoverage     = w.contains("cloudCoverage")     ? w["cloudCoverage"].asFloat(-1.0f)     : -1.0f;
                k.cloudDensity      = w.contains("cloudDensity")      ? w["cloudDensity"].asFloat(-1.0f)      : -1.0f;
                k.cloudType         = w.contains("cloudType")         ? w["cloudType"].asFloat(-1.0f)         : -1.0f;
                k.heightFogDensity  = w.contains("heightFogDensity")  ? w["heightFogDensity"].asFloat(-1.0f)  : -1.0f;
                k.fogNoise          = w.contains("fogNoise")          ? w["fogNoise"].asFloat(-1.0f)          : -1.0f;
                k.cirrusCoverage    = w.contains("cirrusCoverage")    ? w["cirrusCoverage"].asFloat(-1.0f)    : -1.0f;
                if (w.contains("exposureEV")) { k.exposureEV = w["exposureEV"].asFloat(0.0f); k.hasExposure = true; }
            }
            else
            {
                k.cloudCoverage = k.cloudDensity = k.cloudType = -1.0f;
                k.heightFogDensity = k.fogNoise = k.cirrusCoverage = -1.0f;
            }
            shots.push_back(k);
        }
        std::stable_sort(shots.begin(), shots.end(), [](const CinematicKey& a, const CinematicKey& b) { return a.time < b.time; });

        // Carry-forward: weather channels a key omits inherit the previous key's value
        // (the first key inherits the EnvironmentComponent defaults).
        CinematicKey base{};
        const CinematicKey* prev = &base;
        for (CinematicKey& k : shots)
        {
            if (k.cloudCoverage < 0.0f)    k.cloudCoverage = prev->cloudCoverage;
            if (k.cloudDensity < 0.0f)     k.cloudDensity = prev->cloudDensity;
            if (k.cloudType < 0.0f)        k.cloudType = prev->cloudType;
            if (k.heightFogDensity < 0.0f) k.heightFogDensity = prev->heightFogDensity;
            if (k.fogNoise < 0.0f)         k.fogNoise = prev->fogNoise;
            if (k.cirrusCoverage < 0.0f)   k.cirrusCoverage = prev->cirrusCoverage;
            if (k.timeOfDay < 0.0f && prev != &base) k.timeOfDay = prev->timeOfDay;
            if (!k.hasExposure && prev != &base) { k.exposureEV = prev->exposureEV; k.hasExposure = prev->hasExposure; }
            if (k.focusDistance < 0.0f && prev->hasDof) k.focusDistance = prev->focusDistance;
            if (k.fStop < 0.0f && prev->hasDof)         k.fStop         = prev->fStop;
            if (!k.hasDof && prev->hasDof)              { k.hasDof = true; k.focalLengthMm = prev->focalLengthMm; }
            if (k.hasDof)
            {
                if (k.focusDistance <= 0.0f) k.focusDistance = 10.0f;
                if (k.fStop <= 0.0f)         k.fStop         = 2.8f;
            }
            prev = &k;
        }
        if (!shots.empty()) next.duration = (std::max)(next.duration, shots.back().time);
        *this = std::move(next);
        return true;
    }

    bool CinematicSequence::readTracks(const JsonValue& root, std::string& err)
    {
        const auto curve = [](const JsonValue& list, const char* name, u32 count, Curve& out) {
            for (const JsonValue& k : list.asArray())
            {
                if (!k.contains(name)) continue;
                Curve::Key key;
                key.time = timeOf(k);
                key.stop = k["stop"].asBool();
                key.even = k["even"].asBool();
                const JsonValue& v = k[name];
                for (u32 i = 0; i < count; ++i) key.value[i] = v.isArray() ? v[i].asFloat() : (v.isBool() ? (v.asBool() ? 1.0f : 0.0f) : v.asFloat());
                out.keys.push_back(key);
            }
            byTime(out.keys);
        };
        for (const JsonValue& j : root["tracks"].asArray())
        {
            SequenceTrack& t = tracks.emplace_back();
            t.entity = j["entity"].asString();
            t.faces  = j["faces"].asBool();
            if (t.entity.empty()) { err = "a track needs an entity"; return false; }
            curve(j["move"], "pos", 3, t.position);
            curve(j["move"], "scale", 3, t.scale);
            for (const JsonValue& k : j["move"].asArray())
                if (k.contains("rot")) t.turns.push_back({ timeOf(k), Quat::fromEulerDegrees(vec3Of(k["rot"])), k["even"].asBool() });
            byTime(t.turns);
            for (const JsonValue& f : j["fields"].asArray())
            {
                SequenceTrack::Field& field = t.fields.emplace_back();
                field.path = f["field"].asString();
                const JsonValue& first = f["keys"][usize{ 0 }]["value"];
                field.steps = first.isBool();
                field.count = first.isArray() ? static_cast<u32>((std::min)(first.size(), usize{ 4 })) : 1u;
                curve(f["keys"], "value", field.count, field.curve);
                if (field.path.find('.') == std::string::npos || field.curve.keys.empty()) { err = std::format("'{}' of {}: it takes \"field\": \"Light.intensity\" and keys with a value", field.path, t.entity); return false; }
            }
            for (const JsonValue& c : j["clips"].asArray())
                t.clips.push_back({ timeOf(c), c["clip"].asString(), c["bone"].asString(), c["rate"].asFloat(1.0f), c["fade"].asFloat(0.2f), c["stays"].asBool() });
            byTime(t.clips);
        }
        for (const JsonValue& s : root["sounds"].asArray()) sounds.push_back({ timeOf(s), s["sound"].asString(), s["at"].asString(), s["volume"].asFloat(0.8f) });
        for (const JsonValue& l : root["lines"].asArray()) lines.push_back({ timeOf(l), (std::max)(l["seconds"].asFloat(3.0f), 0.0f), l["who"].asString(), l["text"].asString() });
        for (const JsonValue& m : root["messages"].asArray())
        {
            messages.push_back({ timeOf(m), m["to"].asString(), m["message"].asString(), m["value"] });
            if (messages.back().name.empty()) { err = "a message needs its name in \"message\""; return false; }
        }
        byTime(sounds);
        byTime(lines);
        byTime(messages);
        curve(root["fade"], "value", 1, fade);
        blendIn   = std::clamp(root["blendIn"].asFloat(), 0.0f, 60.0f);
        blendOut  = std::clamp(root["blendOut"].asFloat(), 0.0f, 60.0f);
        skippable = root["skip"].asBool(true);
        return true;
    }

    void Curve::sample(f32 t, f32* out, u32 count) const
    {
        if (keys.empty()) return;
        const auto after = std::upper_bound(keys.begin(), keys.end(), t, [](f32 x, const Key& k) { return x < k.time; });
        if (after == keys.begin() || after == keys.end())
        {
            const Key& k = after == keys.end() ? keys.back() : keys.front();
            for (u32 i = 0; i < count; ++i) out[i] = k.value[i];
            return;
        }
        const usize b = static_cast<usize>(after - keys.begin()), a = b - 1;
        const f32 span = keys[b].time - keys[a].time;
        const f32 x = (t - keys[a].time) / span;
        for (u32 i = 0; i < count; ++i)
        {
            const f32 va = keys[a].value[i], vb = keys[b].value[i];
            if (keys[a].even) { out[i] = lerp(va, vb, x); continue; }
            // The speed at a key, per second: 0 where it turns around, and never so much that the curve swings over
            // (Fritsch and Carlson, "Monotone Piecewise Cubic Interpolation", 1980).
            const auto speed = [&](usize k) {
                if (k == 0 || k + 1 == keys.size() || keys[k].stop) return 0.0f;
                const f32 before = (keys[k].value[i] - keys[k - 1].value[i]) / (std::max)(keys[k].time - keys[k - 1].time, 1e-5f);
                const f32 behind = (keys[k + 1].value[i] - keys[k].value[i]) / (std::max)(keys[k + 1].time - keys[k].time, 1e-5f);
                if (before * behind <= 0.0f) return 0.0f;
                return 2.0f * before * behind / (before + behind);
            };
            const f32 x2 = x * x, x3 = x2 * x;
            const f32 y = va * (2 * x3 - 3 * x2 + 1) + vb * (3 * x2 - 2 * x3) + span * (speed(a) * (x3 - 2 * x2 + x) + speed(b) * (x3 - x2));
            out[i] = std::clamp(y, (std::min)(va, vb), (std::max)(va, vb));
        }
    }

    // ---- the entities of a sequence -------------------------------------------------------------------------------------
    namespace
    {
        bool numbers(const reflect::FieldInfo& f, void* object, f32* v, u32 count, bool write)
        {
            using reflect::FieldType;
            switch (f.type)
            {
                case FieldType::Float: if (write) f.ref<f32>(object) = v[0]; else v[0] = f.ref<f32>(object); return count == 1;
                case FieldType::Int:   if (write) f.ref<i32>(object) = static_cast<i32>(std::lround(v[0])); else v[0] = static_cast<f32>(f.ref<i32>(object)); return count == 1;
                case FieldType::UInt:  if (write) f.ref<u32>(object) = static_cast<u32>((std::max)(0l, std::lround(v[0]))); else v[0] = static_cast<f32>(f.ref<u32>(object)); return count == 1;
                case FieldType::Bool:  if (write) f.ref<bool>(object) = v[0] >= 0.5f; else v[0] = f.ref<bool>(object) ? 1.0f : 0.0f; return count == 1;
                case FieldType::Vec3: case FieldType::Color:
                    for (u32 i = 0; i < 3; ++i) if (write) (&f.ref<Vec3>(object).x)[i] = v[i]; else v[i] = (&f.ref<Vec3>(object).x)[i];
                    return count == 3;
                default: return false;
            }
        }
    }

    void SequenceStage::bind(const CinematicSequence& sequence, world::Scene& scene, std::vector<std::string>* problems)
    {
        clear();
        m_sequence = &sequence;
        const auto problem = [&](std::string s) { if (problems) problems->push_back(std::move(s)); };
        for (u32 i = 0; i < sequence.tracks.size(); ++i)
        {
            const SequenceTrack& t = sequence.tracks[i];
            const ecs::EntityId e = scene.findByName(t.entity);
            if (!scene.isValid(e)) { problem(std::format("there is no entity '{}'", t.entity)); continue; }
            Track& b = m_tracks.emplace_back();
            b.entity = e;
            b.index  = i;
            const world::TransformComponent& tr = scene.transform(e);
            b.position = tr.position;
            b.rotation = tr.rotation;
            b.scale    = tr.scale;
            for (u32 k = 0; k < t.fields.size(); ++k)
            {
                const std::string& path = t.fields[k].path;
                const usize dot = path.find('.');
                Field f;
                f.type  = reflect::TypeRegistry::instance().find(path.substr(0, dot));
                f.field = f.type && f.type->isComponent ? f.type->field(path.substr(dot + 1)) : nullptr;
                f.index = k;
                void* object = f.field ? f.type->get(scene.registry(), e) : nullptr;
                if (!object) { problem(std::format("{} has no {}", t.entity, path)); continue; }
                if (f.field->isArray || !numbers(*f.field, object, f.before, t.fields[k].count, false))
                {
                    problem(std::format("{} of {} cannot be moved with {} number{}", path, t.entity, t.fields[k].count, t.fields[k].count == 1 ? "" : "s"));
                    continue;
                }
                b.fields.push_back(f);
            }
        }
    }

    void SequenceStage::pose(world::Scene& scene, f32 time)
    {
        if (!m_sequence) return;
        for (const Track& b : m_tracks)
        {
            if (!scene.isValid(b.entity)) continue;
            const SequenceTrack& t = m_sequence->tracks[b.index];
            world::TransformComponent& tr = scene.transform(b.entity);
            if (!t.position.keys.empty())
            {
                f32 p[4]{}, q[4]{};
                t.position.sample(time, p, 3);
                tr.position = DVec3(Vec3{ p[0], p[1], p[2] });
                if (t.faces)
                {
                    // Where it is a moment later, or was a moment before; at the end of its way it keeps its direction.
                    t.position.sample(time + 0.05f, q, 3);
                    Vec3 d{ q[0] - p[0], 0.0f, q[2] - p[2] };
                    if (d.lengthSq() < 1e-8f) { t.position.sample(time - 0.05f, q, 3); d = { p[0] - q[0], 0.0f, p[2] - q[2] }; }
                    if (d.lengthSq() > 1e-8f) tr.rotation = Quat::fromEulerRadians({ 0.0f, std::atan2(d.x, d.z), 0.0f });
                }
                // A body that is carried along does not fall or slide meanwhile.
                if (auto* cc = scene.registry().tryGet<world::CharacterControllerComponent>(b.entity)) { cc->velocity = {}; cc->aiMove = {}; }
                if (auto* rb = scene.registry().tryGet<world::RigidBodyComponent>(b.entity)) { rb->linearVelocity = {}; rb->angularVelocity = {}; }
            }
            if (!t.turns.empty())
            {
                const auto after = std::upper_bound(t.turns.begin(), t.turns.end(), time, [](f32 x, const SequenceTrack::Turn& k) { return x < k.time; });
                if (after == t.turns.begin()) tr.rotation = after->rotation;
                else if (after == t.turns.end()) tr.rotation = t.turns.back().rotation;
                else
                {
                    const SequenceTrack::Turn& a = *(after - 1);
                    const f32 x = (time - a.time) / (after->time - a.time);
                    tr.rotation = Quat::slerp(a.rotation, after->rotation, a.even ? x : x * x * (3.0f - 2.0f * x));
                }
            }
            if (!t.scale.keys.empty())
            {
                f32 s[4]{};
                t.scale.sample(time, s, 3);
                tr.scale = { s[0], s[1], s[2] };
            }
            for (const Field& f : b.fields)
            {
                void* object = f.type->get(scene.registry(), b.entity);
                if (!object) continue;
                const SequenceTrack::Field& field = t.fields[f.index];
                f32 v[4]{};
                if (field.steps)  // the last key that has come
                {
                    const auto after = std::upper_bound(field.curve.keys.begin(), field.curve.keys.end(), time, [](f32 x, const Curve::Key& k) { return x < k.time; });
                    v[0] = (after == field.curve.keys.begin() ? after : after - 1)->value[0];
                }
                else field.curve.sample(time, v, field.count);
                (void)numbers(*f.field, object, v, field.count, true);
            }
        }
    }

    void SequenceStage::restore(world::Scene& scene)
    {
        if (!m_sequence) return;
        // The other way round: an entity with two tracks was remembered twice, first as it really was.
        for (usize i = m_tracks.size(); i-- > 0;)
        {
            Track& b = m_tracks[i];
            if (!scene.isValid(b.entity)) continue;
            world::TransformComponent& tr = scene.transform(b.entity);
            tr.position = b.position;
            tr.rotation = b.rotation;
            tr.scale    = b.scale;
            for (Field& f : b.fields)
                if (void* object = f.type->get(scene.registry(), b.entity)) (void)numbers(*f.field, object, f.before, m_sequence->tracks[b.index].fields[f.index].count, true);
        }
    }

    std::vector<MovableField> movableFields(world::Scene& scene, ecs::EntityId entity)
    {
        std::vector<MovableField> out;
        for (const reflect::TypeInfo* type : reflect::TypeRegistry::instance().components())
        {
            void* object = type->name == "Transform" ? nullptr : type->get(scene.registry(), entity);
            if (!object) continue;
            for (const reflect::FieldInfo& f : type->fields)
            {
                MovableField m{ type->name + "." + f.name };
                if (f.isArray) continue;
                if (numbers(f, object, m.value, 1, false) || numbers(f, object, m.value, m.count = 3, false)) out.push_back(std::move(m));
            }
        }
        return out;
    }

    void applyWeather(const CinematicSample& s, world::EnvironmentComponent& env)
    {
        env.cloudCoverage    = s.cloudCoverage;
        env.cloudDensity     = s.cloudDensity;
        env.cloudType        = s.cloudType;
        env.heightFogDensity = s.heightFogDensity;
        env.fogNoise         = s.fogNoise;
        env.cirrusCoverage   = s.cirrusCoverage;
        if (s.hasExposure) env.exposureEV = s.exposureEV;
    }

    CinematicSequence CinematicSequence::defaultFlyover()
    {
        // 60 s over the Phase 3 demo scene (terrain 140x140 m around the origin, hero
        // objects at (0,0), pine forest within r=55 m): wide establishing shot in,
        // low pass over the showcase, pull up over the pines, out to a dusk wide as a
        // weather front rolls in (coverage + fog up, sun down to sunset).
        CinematicSequence s{};
        s.duration = 60.0f;
        auto key = [](f32 t, Vec3 pos, Vec3 look, f32 fov, f32 tod) {
            CinematicKey k{};
            k.time = t; k.position = pos; k.lookAt = look; k.hasLookAt = true;
            k.fovDegrees = fov; k.timeOfDay = tod;
            return k;
        };
        s.keys.push_back(key( 0.0f, {  55.0f, 26.0f,  55.0f }, { 0.0f, 4.0f,  0.0f }, 55.0f,  9.0f));
        s.keys.back().cloudCoverage = 0.25f; s.keys.back().heightFogDensity = 0.0022f; s.keys.back().cirrusCoverage = 0.3f;
        s.keys.push_back(key(15.0f, {  18.0f, 10.0f,  26.0f }, { 0.0f, 3.0f,  0.0f }, 50.0f, 11.0f));
        s.keys.back().cloudCoverage = 0.35f; s.keys.back().heightFogDensity = 0.0025f;
        s.keys.push_back(key(30.0f, { -14.0f,  6.0f,  12.0f }, { 0.0f, 2.5f,  0.0f }, 45.0f, 14.5f));
        s.keys.back().cloudCoverage = 0.45f; s.keys.back().heightFogDensity = 0.0028f;
        s.keys.push_back(key(45.0f, {  30.0f, 18.0f, -30.0f }, { 0.0f, 5.0f,  0.0f }, 55.0f, 17.5f));
        s.keys.back().cloudCoverage = 0.65f; s.keys.back().heightFogDensity = 0.0035f; s.keys.back().cirrusCoverage = 0.5f;
        s.keys.push_back(key(60.0f, { -40.0f, 30.0f, -45.0f }, { 0.0f, 6.0f,  0.0f }, 60.0f, 19.8f));
        s.keys.back().cloudCoverage = 0.85f; s.keys.back().cloudDensity = 0.05f; s.keys.back().heightFogDensity = 0.005f;
        s.keys.back().cirrusCoverage = 0.6f; s.keys.back().fogNoise = 0.6f; s.keys.back().hasExposure = true; s.keys.back().exposureEV = 0.3f;
        return s;
    }

    CinematicSample CinematicSequence::sample(f32 t) const
    {
        CinematicSample s{};
        if (keys.empty()) return s;
        const f32 dur = (std::max)(duration, keys.back().time);
        t = std::clamp(t, 0.0f, dur);

        usize i = 0;
        while (i + 1 < keys.size() && keys[i + 1].time < t) ++i;
        const usize n = keys.size();
        if (i + 1 < n && keys[i + 1].cut && keys[i + 1].time <= t) ++i;  // the picture of the cut itself is the new one
        // The path of a shot goes from one cut to the next.
        const bool last = i + 1 >= n || keys[i + 1].cut;
        const CinematicKey& k0 = keys[i > 0 && !keys[i].cut ? i - 1 : i];
        const CinematicKey& k1 = keys[i];
        const CinematicKey& k2 = keys[last ? i : i + 1];
        const CinematicKey& k3 = keys[last ? i : (i + 2 < n && !keys[i + 2].cut ? i + 2 : i + 1)];
        for (usize k = 1; k <= i; ++k) if (keys[k].cut) ++s.shot;
        const f32 span = (std::max)(1e-4f, k2.time - k1.time);
        const f32 u = std::clamp((t - k1.time) / span, 0.0f, 1.0f);

        // Look target of a key without an explicit lookAt: 100 m along its yaw/pitch.
        auto lookOf = [](const CinematicKey& k) {
            if (k.hasLookAt) return k.lookAt;
            const f32 cp = std::cos(k.pitch);
            return k.position + Vec3{ cp * std::sin(k.yaw), std::sin(k.pitch), cp * std::cos(k.yaw) } * 100.0f;
        };

        s.position   = crPoint(k0.position, k1.position, k2.position, k3.position, u);
        const Vec3 look = crPoint(lookOf(k0), lookOf(k1), lookOf(k2), lookOf(k3), u);
        Vec3 d = look - s.position;
        const f32 len = (std::max)(1e-4f, d.length());
        d = d * (1.0f / len);
        s.pitch = std::asin(std::clamp(d.y, -1.0f, 1.0f));
        s.yaw   = std::atan2(d.x, d.z);

        s.fovDegrees = lerp(k1.fovDegrees, k2.fovDegrees, u);
        const f32 todA = k1.timeOfDay >= 0.0f ? k1.timeOfDay : k2.timeOfDay;
        const f32 todB = k2.timeOfDay >= 0.0f ? k2.timeOfDay : k1.timeOfDay;
        if (todA >= 0.0f && todB >= 0.0f) s.timeOfDay = lerpHours(todA, todB, u);
        s.cloudCoverage    = lerp(k1.cloudCoverage, k2.cloudCoverage, u);
        s.cloudDensity     = lerp(k1.cloudDensity, k2.cloudDensity, u);
        s.cloudType        = lerp(k1.cloudType, k2.cloudType, u);
        s.heightFogDensity = lerp(k1.heightFogDensity, k2.heightFogDensity, u);
        s.fogNoise         = lerp(k1.fogNoise, k2.fogNoise, u);
        s.cirrusCoverage   = lerp(k1.cirrusCoverage, k2.cirrusCoverage, u);
        s.exposureEV       = lerp(k1.exposureEV, k2.exposureEV, u);
        s.hasExposure      = k1.hasExposure || k2.hasExposure;
        if (k1.hasDof || k2.hasDof)
        {
            const f32 fdA = k1.hasDof ? k1.focusDistance : k2.focusDistance;
            const f32 fdB = k2.hasDof ? k2.focusDistance : k1.focusDistance;
            const f32 fsA = k1.hasDof ? k1.fStop : k2.fStop;
            const f32 fsB = k2.hasDof ? k2.fStop : k1.fStop;
            const f32 flA = k1.hasDof ? k1.focalLengthMm : k2.focalLengthMm;
            const f32 flB = k2.hasDof ? k2.focalLengthMm : k1.focalLengthMm;
            s.focusDistance = lerp(fdA, fdB, u);
            s.fStop         = lerp(fsA, fsB, u);
            s.focalLengthMm = lerp(flA, flB, u);
            s.hasDof        = s.focusDistance > 0.05f && s.fStop > 0.1f;
        }
        return s;
    }
}

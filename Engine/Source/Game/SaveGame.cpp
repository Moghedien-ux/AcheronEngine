#include <Acheron/Game/SaveGame.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/WorldMap.h>
#include <Windows.h>
#include <ShlObj.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <set>
#include <unordered_map>

namespace acheron::game
{
    // ---- differences --------------------------------------------------------------------------------------------------
    //   { "set": value }
    //   { "in": { key: difference }, "gone": [ key ] }                                 of objects
    //   { "each": { element: difference }, "gone": [ element ], "new": [ value ], "order": [ element ] }   of lists; order: only when it is not the old one + new
    namespace
    {
        std::string elementKey(const JsonValue& e)
        {
            if (const std::string& u = e["uuid"].asString(); !u.empty()) return u;
            if (const std::string& i = e["id"].asString(); !i.empty()) return "id:" + i;
            return {};
        }

        // Empty when one element has no name or two have the same.
        std::vector<std::string> elementKeys(const JsonValue::Array& a)
        {
            std::vector<std::string> out;
            std::set<std::string_view> seen;
            out.reserve(a.size());
            for (const JsonValue& e : a) out.push_back(elementKey(e));
            for (const std::string& k : out) if (k.empty() || !seen.insert(k).second) return {};
            return out;
        }

        JsonValue setTo(const JsonValue& v) { JsonValue::Object o; o["set"] = v; return JsonValue(std::move(o)); }
    }

    bool jsonEqual(const JsonValue& a, const JsonValue& b)
    {
        if (a.isNumber()) return b.isNumber() && a.asNumber() == b.asNumber();
        if (a.isString()) return b.isString() && a.asString() == b.asString();
        if (a.isBool())   return b.isBool() && a.asBool() == b.asBool();
        if (a.isNull())   return b.isNull();
        if (a.size() != b.size()) return false;
        if (a.isArray())
        {
            if (!b.isArray()) return false;
            for (usize i = 0; i < a.size(); ++i) if (!jsonEqual(a[i], b[i])) return false;
            return true;
        }
        if (!b.isObject()) return false;
        auto x = a.asObject().begin();
        for (auto y = b.asObject().begin(); y != b.asObject().end(); ++x, ++y) if (x->first != y->first || !jsonEqual(x->second, y->second)) return false;
        return true;
    }

    std::optional<JsonValue> jsonDifference(const JsonValue& from, const JsonValue& to)
    {
        if (from.isObject() && to.isObject())
        {
            JsonValue::Object in;
            JsonValue::Array gone;
            for (const auto& [key, v] : from.asObject()) if (!to.contains(key)) gone.emplace_back(key);
            for (const auto& [key, v] : to.asObject())
            {
                if (!from.contains(key)) in[key] = setTo(v);
                else if (std::optional<JsonValue> d = jsonDifference(from[key], v)) in[key] = std::move(*d);
            }
            if (in.empty() && gone.empty()) return std::nullopt;
            JsonValue::Object out;
            if (!in.empty()) out["in"] = JsonValue(std::move(in));
            if (!gone.empty()) out["gone"] = JsonValue(std::move(gone));
            return JsonValue(std::move(out));
        }
        if (from.isArray() && to.isArray() && from.size() > 0 && to.size() > 0)
        {
            const std::vector<std::string> before = elementKeys(from.asArray()), after = elementKeys(to.asArray());
            if (!before.empty() && !after.empty())
            {
                std::unordered_map<std::string_view, usize> old, now;
                for (usize i = 0; i < before.size(); ++i) old[before[i]] = i;
                for (usize i = 0; i < after.size(); ++i) now[after[i]] = i;
                JsonValue::Object each;
                JsonValue::Array gone, fresh;
                std::vector<std::string_view> order;
                for (const std::string& k : before) { if (now.contains(k)) order.push_back(k); else gone.emplace_back(k); }
                for (usize i = 0; i < after.size(); ++i)
                {
                    const auto it = old.find(after[i]);
                    if (it == old.end()) { fresh.push_back(to[i]); order.push_back(after[i]); }
                    else if (std::optional<JsonValue> d = jsonDifference(from[it->second], to[i])) each[after[i]] = std::move(*d);
                }
                const bool sameOrder = std::equal(order.begin(), order.end(), after.begin(), after.end());
                if (each.empty() && gone.empty() && fresh.empty() && sameOrder) return std::nullopt;
                JsonValue::Object out;
                if (!each.empty()) out["each"] = JsonValue(std::move(each));
                if (!gone.empty()) out["gone"] = JsonValue(std::move(gone));
                if (!fresh.empty()) out["new"] = JsonValue(std::move(fresh));
                if (!sameOrder)
                {
                    JsonValue::Array keys;
                    for (const std::string& k : after) keys.emplace_back(k);
                    out["order"] = JsonValue(std::move(keys));
                }
                return JsonValue(std::move(out));
            }
        }
        if (jsonEqual(from, to)) return std::nullopt;
        return setTo(to);
    }

    JsonValue jsonApply(const JsonValue& to, const JsonValue& d)
    {
        if (d.contains("set")) return d["set"];
        if (d.contains("each") || d.contains("new") || d.contains("order") || (to.isArray() && d.contains("gone")))
        {
            std::set<std::string> gone;
            for (const JsonValue& k : d["gone"].asArray()) gone.insert(k.asString());
            JsonValue::Array out;
            std::set<std::string> have;
            for (const JsonValue& e : to.asArray())
            {
                const std::string key = elementKey(e);
                if (gone.contains(key)) continue;
                have.insert(key);
                out.push_back(d["each"].contains(key) ? jsonApply(e, d["each"][key]) : e);
            }
            for (const JsonValue& e : d["new"].asArray()) if (have.insert(elementKey(e)).second) out.push_back(e);
            if (const JsonValue::Array& order = d["order"].asArray(); !order.empty())
            {
                std::unordered_map<std::string, usize> place;
                for (usize i = 0; i < order.size(); ++i) place[order[i].asString()] = i;
                const auto at = [&](const JsonValue& e) { const auto it = place.find(elementKey(e)); return it == place.end() ? order.size() : it->second; };
                std::stable_sort(out.begin(), out.end(), [&](const JsonValue& a, const JsonValue& b) { return at(a) < at(b); });
            }
            return JsonValue(std::move(out));
        }
        JsonValue::Object out = to.asObject();
        for (const JsonValue& k : d["gone"].asArray()) out.erase(k.asString());
        for (const auto& [key, inner] : d["in"].asObject()) out[key] = jsonApply(to[key], inner);
        return JsonValue(std::move(out));
    }

    // ---- components ---------------------------------------------------------------------------------------------------
    namespace
    {
        using namespace world;

        JsonValue vec(const Vec3& v) { return JsonValue(JsonValue::Array{ JsonValue(v.x), JsonValue(v.y), JsonValue(v.z) }); }
        Vec3 vec(const JsonValue& j) { return { j[0].asFloat(), j[1].asFloat(), j[2].asFloat() }; }
    }

    JsonValue saveComponentState(const Scene& scene, const content::AssetDatabase& assets, const std::vector<ecs::EntityId>* only)
    {
        JsonValue::Object out;
        auto& reg = const_cast<ecs::Registry&>(scene.registry());
        std::unordered_map<u64, JsonValue::Object> of;
        const auto at = [&](ecs::EntityId e) -> JsonValue::Object& { return of[scene.uuid(e)]; };
        const auto each = [&]<typename T>(std::type_identity<T>, auto&& f) {  // of all, or of these (T25.4)
            if (!only) { reg.each<T>(f); return; }
            for (const ecs::EntityId e : *only) if (T* c = reg.tryGet<T>(e)) f(e, *c);
        };
        each(std::type_identity<RigidBodyComponent>{}, [&](ecs::EntityId e, const RigidBodyComponent& b) {
            if (b.bodyType != RigidBodyType::Dynamic) return;
            JsonValue::Object o;
            if (b.sleeping) o["sleeping"] = true;
            else { o["velocity"] = vec(b.linearVelocity); o["spin"] = vec(b.angularVelocity); }
            at(e)["body"] = JsonValue(std::move(o));
        });
        each(std::type_identity<OscillatorComponent>{}, [&](ecs::EntityId e, const OscillatorComponent& o) {  // it swings around this, not around where it is now
            if (o.originCaptured) at(e)["swingsAround"] = JsonValue(JsonValue::Array{ JsonValue(o.origin.x), JsonValue(o.origin.y), JsonValue(o.origin.z) });
        });
        each(std::type_identity<CharacterControllerComponent>{}, [&](ecs::EntityId e, const CharacterControllerComponent& c) {
            JsonValue::Object o;
            o["velocity"] = vec(c.velocity);
            o["yaw"]      = c.yaw;
            if (c.aiMove.lengthSq() > 0.0f) o["move"] = vec(c.aiMove);
            if (c.facing) o["faceYaw"] = c.faceYaw;
            if (c.rooted) o["rooted"] = true;
            if (c.dashLeft > 0.0f) { o["dash"] = vec(c.dash); o["dashSeconds"] = c.dashSeconds; o["dashLeft"] = c.dashLeft; }
            at(e)["walk"] = JsonValue(std::move(o));
        });
        each(std::type_identity<AttributesComponent>{}, [&](ecs::EntityId e, const AttributesComponent& a) {
            if (a.run.parsed.empty()) return;
            JsonValue::Object o, values;
            for (const auto& x : a.run.attributes) values[x.name] = JsonValue(JsonValue::Array{ JsonValue(x.value), JsonValue(x.rest), JsonValue(x.empty) });
            JsonValue::Array effects;
            for (const auto& f : a.run.effects)
            {
                JsonValue::Object x;
                x["name"] = f.name; x["attribute"] = f.attribute; x["seconds"] = f.seconds; x["perSecond"] = f.perSecond; x["add"] = f.add; x["multiply"] = f.multiply;
                effects.emplace_back(std::move(x));
            }
            o["values"]  = JsonValue(std::move(values));
            o["effects"] = JsonValue(std::move(effects));
            at(e)["attributes"] = JsonValue(std::move(o));
        });
        each(std::type_identity<SkinnedMeshComponent>{}, [&](ecs::EntityId e, const SkinnedMeshComponent& s) {
            JsonValue::Object o;
            o["time"] = s.animTime;
            JsonValue::Array layers;
            for (const AnimLayer& l : s.layers)
            {
                if (l.leaving) continue;
                JsonValue::Object x;
                x["clip"] = assets.pathOf(l.clip); x["slot"] = l.slot; x["bone"] = l.bone; x["time"] = l.time; x["rate"] = l.rate; x["weight"] = l.weight;
                x["fadeIn"] = l.fadeIn; x["fadeOut"] = l.fadeOut; x["stays"] = l.stays;
                if (!l.maskName.empty()) x["mask"] = l.maskName;  // T22.1
                if (l.targetWeight != 1.0f) x["strength"] = l.targetWeight;
                if (l.blendMode) { x["added"] = true; x["reference"] = assets.pathOf(l.referenceClip); x["referenceTime"] = l.referenceTime; x["referenceRest"] = l.referenceFromRest; }
                layers.emplace_back(std::move(x));
            }
            if (!layers.empty()) o["layers"] = JsonValue(std::move(layers));
            if (const anim::AnimGraphPlayer* gp = anim::inspectEntityAnimGraph(s); gp && gp->graph)
            {
                o["graph"]      = assets.pathOf(gp->graphId);
                o["graphState"] = gp->saveState();
            }
            at(e)["anim"] = JsonValue(std::move(o));
        });
        each(std::type_identity<HeroComponent>{}, [&](ecs::EntityId e, const HeroComponent& h) { if (scene.isValid(h.run.lock)) at(e)["lock"] = reflect::uuidText(scene.uuid(h.run.lock)); });
        each(std::type_identity<WorldMapComponent>{}, [&](ecs::EntityId e, const WorldMapComponent& m) { if (std::string seen = writeSeen(m); !seen.empty()) at(e)["seen"] = std::move(seen); });  // T26.15
        for (auto& [uuid, o] : of) out[reflect::uuidText(uuid)] = JsonValue(std::move(o));
        return JsonValue(std::move(out));
    }

    void loadComponentState(Scene& scene, const JsonValue& state)
    {
        auto& reg = scene.registry();
        u32 play = 0x80000000u;  // far from the numbers new actions get
        for (const auto& [name, o] : state.asObject())
        {
            const ecs::EntityId e = scene.findByUuid(reflect::uuidOf(name));
            if (!scene.isValid(e)) continue;
            if (auto* b = reg.tryGet<RigidBodyComponent>(e); b && o.contains("body"))
            {
                b->linearVelocity  = vec(o["body"]["velocity"]);
                b->angularVelocity = vec(o["body"]["spin"]);
                b->sleeping        = o["body"]["sleeping"].asBool();
            }
            if (auto* s = reg.tryGet<OscillatorComponent>(e); s && o.contains("swingsAround"))
            {
                const JsonValue& v = o["swingsAround"];
                s->origin = { v[0].asNumber(), v[1].asNumber(), v[2].asNumber() };
                s->originCaptured = true;
            }
            if (auto* c = reg.tryGet<CharacterControllerComponent>(e); c && o.contains("walk"))
            {
                const JsonValue& w = o["walk"];
                c->velocity    = vec(w["velocity"]);
                c->yaw         = w["yaw"].asFloat();
                c->aiMove      = vec(w["move"]);
                c->facing      = w.contains("faceYaw");
                c->faceYaw     = w["faceYaw"].asFloat();
                c->rooted      = w["rooted"].asBool();
                c->dash        = vec(w["dash"]);
                c->dashSeconds = w["dashSeconds"].asFloat();
                c->dashLeft    = w["dashLeft"].asFloat();
            }
            if (auto* a = reg.tryGet<AttributesComponent>(e); a && o.contains("attributes"))
            {
                (void)readAttributes(*a);  // what a newer version of the game says about them; then where they were
                for (auto& x : a->run.attributes)
                {
                    const JsonValue& v = o["attributes"]["values"][x.name];
                    if (!v.isArray()) continue;
                    x.value = std::clamp(v[0].asFloat(), 0.0f, x.most);
                    x.rest  = v[1].asFloat();
                    x.empty = v[2].asBool();
                }
                a->run.effects.clear();
                for (const JsonValue& f : o["attributes"]["effects"].asArray())
                    a->run.effects.push_back({ f["name"].asString(), f["attribute"].asString(), f["seconds"].asFloat(), f["perSecond"].asFloat(), f["add"].asFloat(), f["multiply"].asFloat(1.0f) });
            }
            if (auto* s = reg.tryGet<SkinnedMeshComponent>(e); s && o.contains("anim"))
            {
                s->animTime = o["anim"]["time"].asFloat();
                s->layers.clear();
                for (const JsonValue& x : o["anim"]["layers"].asArray())
                {
                    AnimLayer l;
                    l.clip    = content::AssetDatabase::idFromPath(x["clip"].asString());
                    l.slot    = x["slot"].asUint();
                    l.id      = ++play;
                    l.bone    = x["bone"].asInt(-1);
                    l.time    = x["time"].asFloat();
                    l.before  = l.time;
                    l.rate    = x["rate"].asFloat(1.0f);
                    l.weight  = x["weight"].asFloat();
                    l.fadeIn  = x["fadeIn"].asFloat(0.1f);
                    l.fadeOut = x["fadeOut"].asFloat(0.18f);
                    l.stays   = x["stays"].asBool();
                    l.maskName          = x["mask"].asString();
                    l.targetWeight      = x["strength"].asFloat(1.0f);
                    l.blendMode         = x["added"].asBool() ? 1 : 0;
                    l.referenceClip     = x["reference"].asString().empty() ? 0 : content::AssetDatabase::idFromPath(x["reference"].asString());
                    l.referenceTime     = x["referenceTime"].asFloat();
                    l.referenceFromRest = x["referenceRest"].asBool();
                    s->layers.push_back(l);
                }
                if (o["anim"].contains("graphState") && o["anim"]["graphState"].isObject())
                {
                    if (const std::string gp = o["anim"]["graph"].asString(); !gp.empty())
                        s->animGraph.id = content::AssetDatabase::idFromPath(gp);
                    s->pendingGraphStateJson = json::write(o["anim"]["graphState"], false);  // taken over by the next updateSceneAnimations
                }
            }
            if (auto* m = reg.tryGet<WorldMapComponent>(e); m && o.contains("seen")) readSeen(*m, o["seen"].asString());
            if (auto* h = reg.tryGet<HeroComponent>(e); h && o.contains("lock")) h->run.lock = scene.findByUuid(reflect::uuidOf(o["lock"].asString()));
        }
    }

    // ---- files --------------------------------------------------------------------------------------------------------
    namespace
    {
        u64 checksum(std::string_view s)
        {
            u64 h = 14695981039346656037ull;
            for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
            return h;
        }

        std::filesystem::path fileOf(const std::filesystem::path& folder, const std::string& slot, const char* end = ".achsave") { return folder / (slot + end); }

        bool readFile(const std::filesystem::path& file, SaveInfo& info, JsonValue* body, std::string& error)
        {
            std::ifstream f(file, std::ios::binary);
            std::string line;
            if (!f || !std::getline(f, line)) { error = "there is no such save"; return false; }
            const auto head = JsonValue::parse(line);
            if (!head || (*head)["format"].asString() != "AcheronSave") { error = "this is no saved game"; return false; }
            const JsonValue& h = *head;
            info.project     = h["project"].asString();
            info.level       = h["level"].asString();
            info.note        = h["note"].asString();
            info.savedAt     = static_cast<i64>(h["savedAt"].asNumber());
            info.playTime    = h["playTime"].asNumber();
            info.format      = h["version"].asUint();
            info.gameVersion = h["gameVersion"].asUint();
            info.needs.clear();
            for (const JsonValue& n : h["needs"].asArray()) info.needs.push_back(n.asString());
            if (info.format > kSaveFormat) { error = std::format("it was made by a newer version of the engine (format {}, this one knows {})", info.format, kSaveFormat); return false; }
            if (!body) return true;
            const std::string text{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
            if (reflect::uuidText(checksum(text)) != h["checksum"].asString()) { error = "the file is damaged"; return false; }
            auto parsed = JsonValue::parse(text);
            if (!parsed) { error = parsed.error(); return false; }
            *body = std::move(*parsed);
            // A change of the format raises kSaveFormat and brings older bodies up to date here, one step after the other.
            return true;
        }

        bool writeFile(const std::filesystem::path& file, const std::string& head, const std::string& body, std::string& error)
        {
            const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) { error = std::format("cannot write '{}' (error {})", file.string(), GetLastError()); return false; }
            bool ok = true;
            for (const std::string* part : { &head, &body })
                for (usize at = 0; ok && at < part->size();)
                {
                    DWORD written = 0;
                    ok = WriteFile(h, part->data() + at, static_cast<DWORD>((std::min)(part->size() - at, usize{ 1 } << 26)), &written, nullptr) && written > 0;
                    at += written;
                }
            ok = ok && FlushFileBuffers(h);  // on the disk before the old one goes
            if (!ok) error = std::format("cannot write '{}' (error {})", file.string(), GetLastError());
            CloseHandle(h);
            return ok;
        }
    }

    bool validSlot(std::string_view slot) noexcept
    {
        return !slot.empty() && slot.size() <= 64 && std::all_of(slot.begin(), slot.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; });
    }

    bool writeSave(const std::filesystem::path& folder, const SaveInfo& info, const JsonValue& body, std::string& error, u64* bytes)
    {
        if (!validSlot(info.slot)) { error = std::format("'{}' cannot be the name of a save: letters, digits, - and _", info.slot); return false; }
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        const std::string text = json::write(body, false);
        JsonValue::Object h;
        h["format"]      = "AcheronSave";
        h["version"]     = kSaveFormat;
        h["project"]     = info.project;
        h["level"]       = info.level;
        h["note"]        = info.note;
        h["savedAt"]     = static_cast<f64>(info.savedAt);
        h["playTime"]    = info.playTime;
        h["gameVersion"] = info.gameVersion;
        h["checksum"]    = reflect::uuidText(checksum(text));
        if (!info.needs.empty())
        {
            JsonValue::Array needs;
            for (const std::string& n : info.needs) needs.emplace_back(n);
            h["needs"] = JsonValue(std::move(needs));
        }
        const std::string head = json::write(JsonValue(std::move(h)), false) + "\n";
        const std::filesystem::path file = fileOf(folder, info.slot), next = fileOf(folder, info.slot, ".new"), backup = fileOf(folder, info.slot, ".bak");
        if (!writeFile(next, head, text, error)) { std::filesystem::remove(next, ec); return false; }
        // Only a save that can be read is worth keeping as the backup.
        SaveInfo old;
        std::string why;
        JsonValue oldBody;
        if (std::filesystem::exists(file, ec) && readFile(file, old, &oldBody, why)) (void)MoveFileExW(file.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!MoveFileExW(next.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            error = std::format("cannot replace '{}' (error {})", file.string(), GetLastError());
            return false;
        }
        if (bytes) *bytes = head.size() + text.size();
        return true;
    }

    bool readSave(const std::filesystem::path& folder, const std::string& slot, SaveInfo& info, JsonValue* body, std::string& error)
    {
        info = {};
        info.slot = slot;
        if (!validSlot(slot)) { error = std::format("'{}' cannot be the name of a save", slot); return false; }
        if (readFile(fileOf(folder, slot), info, body, error)) return true;
        std::string why;
        if (!readFile(fileOf(folder, slot, ".bak"), info, body, why)) return false;
        ACH_LOG_WARN("Save", "'{}': {}; the one before it is used.", slot, error);
        error.clear();
        info.fromBackup = true;
        return true;
    }

    std::vector<SaveInfo> listSaves(const std::filesystem::path& folder)
    {
        std::vector<SaveInfo> out;
        std::set<std::string> slots;
        std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(folder, ec))
            if (f.path().extension() == ".achsave" || f.path().extension() == ".bak") slots.insert(f.path().stem().string());
        for (const std::string& slot : slots)
        {
            SaveInfo i;
            std::string error;
            if (readSave(folder, slot, i, nullptr, error)) out.push_back(std::move(i));
        }
        std::stable_sort(out.begin(), out.end(), [](const SaveInfo& a, const SaveInfo& b) { return a.savedAt > b.savedAt; });
        return out;
    }

    bool eraseSave(const std::filesystem::path& folder, const std::string& slot)
    {
        if (!validSlot(slot)) return false;
        std::error_code ec;
        const bool had = std::filesystem::remove(fileOf(folder, slot), ec);
        return std::filesystem::remove(fileOf(folder, slot, ".bak"), ec) || had;
    }

    std::filesystem::path defaultSaveFolder(const std::string& project)
    {
        std::string name;
        for (const char c : project) name += std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<u8>(c) < 32 ? '_' : c;
        while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
        if (name.empty()) name = "Game";
        PWSTR path = nullptr;
        std::filesystem::path out = "Saves";
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_SavedGames, KF_FLAG_CREATE, nullptr, &path)) && path) out = path;
        CoTaskMemFree(path);
        return out / std::filesystem::path(reinterpret_cast<const char8_t*>(name.c_str()));
    }
}

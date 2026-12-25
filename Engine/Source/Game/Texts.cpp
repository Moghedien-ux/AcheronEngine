#include <Acheron/Game/Texts.h>
#include <Acheron/Audio/Sounds.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Game/GameProject.h>
#include <Acheron/Game/GameScreens.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <unordered_map>

namespace acheron::game
{
    namespace
    {
        // What a player sees, among the names designers give to things.
        constexpr std::string_view kShown[] = { "prompt", "text", "title", "label", "caption", "message", "speaker", "said" };
        [[nodiscard]] bool isShown(std::string_view name) { return std::find(std::begin(kShown), std::end(kShown), name) != std::end(kShown); }
        // Numbers, keys and signs need no translation.
        [[nodiscard]] bool hasWords(std::string_view s)
        {
            u32 letters = 0;
            for (const char c : s) if (std::isalpha(static_cast<u8>(c)) || static_cast<u8>(c) >= 0x80) ++letters;
            return letters > 1;
        }
        [[nodiscard]] std::string utf8(std::wstring_view w)
        {
            const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<usize>((std::max)(n, 0)), '\0');
            if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
            return s;
        }
        [[nodiscard]] std::string lower(std::string_view s) { std::string o(s); for (char& c : o) c = static_cast<char>(std::tolower(static_cast<u8>(c))); return o; }
        [[nodiscard]] std::string field(std::string_view s)
        {
            if (s.find_first_of(",;\"\r\n\t") == std::string_view::npos && (s.empty() || (s.front() != ' ' && s.back() != ' '))) return std::string(s);
            std::string o = "\"";
            for (const char c : s) { if (c == '"') o += '"'; o += c; }
            return o + '"';
        }
    }

    // ---- files ----------------------------------------------------------------------------------------------------------
    std::optional<Language> readLanguage(const std::string& json, std::string& error)
    {
        const auto j = JsonValue::parse(json);
        if (!j) { error = j.error(); return std::nullopt; }
        if ((*j)["format"].asString() != "AcheronTexts") { error = "this is no file of texts"; return std::nullopt; }
        Language l;
        l.code = (*j)["language"].asString();
        l.name = (*j)["name"].asString();
        if (l.code.empty()) { error = "it does not say which language it is"; return std::nullopt; }
        if (l.name.empty()) l.name = languageName(l.code);
        if ((*j)["texts"].isObject())
            for (const auto& [from, to] : (*j)["texts"].asObject()) if (to.isString() && !to.asString().empty()) l.texts.emplace(from, to.asString());
        return l;
    }

    std::string writeLanguage(const Language& l)
    {
        JsonValue::Object texts;
        for (const auto& [from, to] : l.texts) if (!to.empty()) texts[from] = to;
        return json::write(JsonValue(JsonValue::Object{ { "format", "AcheronTexts" }, { "version", 1 }, { "language", l.code }, { "name", l.name }, { "texts", JsonValue(std::move(texts)) } }), true);
    }

    std::string writeTable(const std::vector<FoundText>& all, const Language& l)
    {
        std::string out = "\xEF\xBB\xBF" "text,where," + field(l.code) + "\r\n";  // with its mark, spreadsheets know that it is UTF-8
        std::set<std::string_view> have;
        const auto row = [&](std::string_view text, std::string_view where) {
            if (!have.insert(text).second) return;
            const auto it = l.texts.find(text);
            out += field(text) + ',' + field(where) + ',' + (it == l.texts.end() ? std::string() : field(it->second)) + "\r\n"; };
        for (const FoundText& t : all) row(t.text, t.where);
        for (const auto& [from, to] : l.texts) row(from, "");
        return out;
    }

    std::optional<u32> readTable(std::string_view csv, Language& into, std::string& error)
    {
        if (csv.starts_with("\xEF\xBB\xBF")) csv.remove_prefix(3);
        const std::string_view head = csv.substr(0, csv.find('\n'));
        const char between = head.find(';') != std::string_view::npos ? ';' : head.find('\t') != std::string_view::npos ? '\t' : ',';  // what the spreadsheet of the country writes
        std::vector<std::vector<std::string>> rows(1);
        std::string now;
        bool quoted = false;
        for (usize i = 0; i < csv.size(); ++i)
        {
            const char c = csv[i];
            if (quoted)
            {
                if (c != '"') now += c;
                else if (i + 1 < csv.size() && csv[i + 1] == '"') { now += '"'; ++i; }
                else quoted = false;
            }
            else if (c == '"' && now.empty()) quoted = true;
            else if (c == between) rows.back().push_back(std::exchange(now, {}));
            else if (c == '\n') { rows.back().push_back(std::exchange(now, {})); rows.emplace_back(); }
            else if (c != '\r') now += c;
        }
        if (quoted) { error = "a quotation mark is never closed"; return std::nullopt; }
        rows.back().push_back(std::move(now));
        const auto& names = rows.front();
        const auto from = std::find(names.begin(), names.end(), "text"), to = std::find(names.begin(), names.end(), into.code);
        if (from == names.end() || to == names.end()) { error = std::format("the first line has to name the columns 'text' and '{}'", into.code); return std::nullopt; }
        const usize a = static_cast<usize>(from - names.begin()), b = static_cast<usize>(to - names.begin());
        u32 count = 0;
        for (usize i = 1; i < rows.size(); ++i)
        {
            if (rows[i].size() <= (std::max)(a, b) || rows[i][a].empty() || rows[i][b].empty()) continue;
            into.texts.insert_or_assign(rows[i][a], rows[i][b]);
            ++count;
        }
        return count;
    }

    // ---- the languages of a game ------------------------------------------------------------------------------------------
    void Texts::set(Language source, std::vector<Language> others)
    {
        const std::string was = m_all[m_current].code;
        const bool first = m_revision == 1;
        std::erase_if(others, [&](Language& l) { if (l.code != source.code) return false; source = std::move(l); return true; });
        std::sort(others.begin(), others.end(), [](const Language& a, const Language& b) { return a.name < b.name; });
        m_all.clear();
        m_all.push_back(std::move(source));
        for (Language& l : others) m_all.push_back(std::move(l));
        m_current = 0;
        missing.clear();
        ++m_revision;
        if (!first) (void)use(was);
    }

    bool Texts::use(std::string_view code)
    {
        const std::string wanted = lower(code);
        const auto look = [&](const std::string& c) { for (usize i = 0; i < m_all.size(); ++i) if (lower(m_all[i].code) == c) return static_cast<i32>(i); return -1; };
        i32 at = look(wanted);
        if (at < 0) at = look(wanted.substr(0, wanted.find('-')));
        if (at < 0)  // "pt" also takes "pt-BR"
            for (usize i = 0; i < m_all.size() && at < 0; ++i) if (lower(m_all[i].code).substr(0, m_all[i].code.find('-')) == wanted.substr(0, wanted.find('-'))) at = static_cast<i32>(i);
        const usize next = static_cast<usize>((std::max)(at, 0));
        if (next != m_current) { m_current = next; missing.clear(); ++m_revision; }
        return at >= 0;
    }

    std::string_view Texts::get(std::string_view text) const
    {
        const Language& l = m_all[m_current];
        if (!l.texts.empty())
            if (const auto it = l.texts.find(text); it != l.texts.end()) return it->second;
        if (remember && m_current > 0 && missing.size() < 4096 && hasWords(text)) missing.emplace(text);
        return text.substr(0, text.find("##"));
    }

    Texts& texts()
    {
        static Texts all;
        return all;
    }

    std::string systemLanguage()
    {
        wchar_t name[LOCALE_NAME_MAX_LENGTH]{};
        const int n = LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0);
        return n > 1 ? utf8({ name, static_cast<usize>(n - 1) }) : std::string("en");
    }

    std::string languageName(std::string_view code)
    {
        const std::wstring wide(code.begin(), code.end());
        wchar_t name[128]{};
        // "German (Germany)" only where the country was named, too.
        const int n = GetLocaleInfoEx(wide.c_str(), code.find('-') == std::string_view::npos ? LOCALE_SNATIVELANGUAGENAME : LOCALE_SNATIVEDISPLAYNAME, name, 128);
        std::string s = n > 1 ? utf8({ name, static_cast<usize>(n - 1) }) : std::string(code);
        if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<u8>(s[0])));
        return s;
    }

    u32 scanLanguages(content::AssetDatabase& assets)
    {
        std::error_code ec;
        u32 count = 0;
        for (auto it = std::filesystem::directory_iterator(assets.contentRoot() + kLanguageFolder, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
            if (it->path().extension() == kTextsExtension) count += assets.resolve(kLanguageFolder + it->path().filename().generic_string(), reflect::AssetKind::Script) != 0;
        return count;
    }

    void loadLanguages(content::AssetDatabase& assets, const std::string& source)
    {
        std::vector<Language> all;
        for (const u64 id : assets.scripts())
        {
            const content::ScriptAsset* s = assets.script(id);
            if (!s || !assets.pathOf(id).ends_with(kTextsExtension)) continue;
            std::string error;
            if (auto l = readLanguage(s->source, error)) all.push_back(std::move(*l));
            else ACH_LOG_WARN("Texts", "{}: {}", assets.pathOf(id), error);
        }
        Language first;
        first.code = source.empty() ? "en" : source;
        first.name = languageName(first.code);
        texts().set(std::move(first), std::move(all));
    }

    // ---- what there is to translate -----------------------------------------------------------------------------------------
    namespace
    {
        struct Finder
        {
            std::vector<FoundText> out;
            std::set<std::string, std::less<>> have;
            std::string where;
            void add(std::string_view text) { if (hasWords(text) && have.emplace(text).second) out.push_back({ std::string(text), where }); }

            void interface_(const JsonValue& doc)
            {
                if (doc["parameters"].isObject()) for (const auto& [name, v] : doc["parameters"].asObject()) if (v.isString() && isShown(name)) add(v.asString());
                widget(doc["root"]);
            }
            void widget(const JsonValue& w)
            {
                for (const char* key : { "text", "label", "format", "suffix" }) if (w[key].isString()) add(w[key].asString());
                for (const JsonValue& o : w["options"].asArray()) if (o.isString()) add(o.asString());
                if (w["parameters"].isObject()) for (const auto& [name, v] : w["parameters"].asObject()) if (v.isString() && isShown(name)) add(v.asString());
                if (w["bindings"].isObject()) for (const auto& [name, v] : w["bindings"].asObject()) if (v.isString() && v.asString().starts_with("=")) calls(v.asString());
                if (w["root"].isObject()) widget(w["root"]);
                for (const JsonValue& c : w["children"].asArray()) widget(c);
            }
            // Fields with names like "prompt", wherever they are.
            void shown(const JsonValue& j, u32 depth = 0)
            {
                if (depth > 48) return;
                if (j.isObject())
                    for (const auto& [key, v] : j.asObject()) { if (v.isString() && isShown(key)) add(v.asString()); else shown(v, depth + 1); }
                else if (j.isArray()) for (const JsonValue& v : j.asArray()) shown(v, depth + 1);
            }
            // The string that begins at s[i]; i is behind it then.
            [[nodiscard]] static std::string literal(std::string_view s, usize& i)
            {
                std::string o;
                for (++i; i < s.size() && s[i] != '"'; ++i)
                {
                    if (s[i] == '\\' && i + 1 < s.size()) { ++i; o += s[i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i]; }
                    else o += s[i];
                }
                ++i;
                return o;
            }
            // translated("...") anywhere
            void calls(std::string_view s)
            {
                for (const std::string_view what : { std::string_view("translated("), std::string_view("subtitle(") })
                    for (usize at = s.find(what); at != std::string_view::npos; at = s.find(what, at + 1))
                    {
                        usize i = s.find_first_not_of(' ', at + what.size());
                        if (i != std::string_view::npos && s[i] == '"') add(literal(s, i));
                    }
            }
            void script(std::string_view source)
            {
                calls(source);
                for (usize start = 0; start < source.size();)
                {
                    const usize end = (std::min)(source.find('\n', start), source.size());
                    std::string_view line = source.substr(start, end - start);
                    start = end + 1;
                    const usize first = line.find_first_not_of(" \t{");
                    if (first == std::string_view::npos) continue;
                    line.remove_prefix(first);
                    if (line.starts_with("//")) continue;
                    if (line.starts_with("property "))
                    {
                        const usize nameEnd = line.find_first_of(" :", 9), equals = line.find('=');
                        if (nameEnd == std::string_view::npos || equals == std::string_view::npos || !isShown(line.substr(9, nameEnd - 9))) continue;
                        usize i = line.find_first_not_of(' ', equals + 1);
                        if (i != std::string_view::npos && line[i] == '"') add(literal(line, i));
                        continue;
                    }
                    // Lines of a conversation: say "...", ask "...", "an answer" { say "..." }
                    const bool answer = line.starts_with("\"");
                    if (!answer && line.find("say ") == std::string_view::npos && line.find("ask ") == std::string_view::npos && !line.starts_with("choose")) continue;
                    for (usize i = line.find('"'); i < line.size(); i = line.find('"', i)) add(literal(line, i));
                }
            }
            // title "...", goal "...", stage: "..."
            void quest(std::string_view source)
            {
                for (usize start = 0; start < source.size();)
                {
                    const usize end = (std::min)(source.find('\n', start), source.size());
                    const std::string_view line = source.substr(start, end - start);
                    start = end + 1;
                    const usize first = line.find_first_not_of(" \t");
                    if (first == std::string_view::npos || line.substr(first).starts_with("//") || line.substr(first).starts_with("sets ")) continue;
                    if (usize i = line.find('"'); i != std::string_view::npos) add(literal(line, i));
                }
            }
        };
    }

    std::vector<FoundText> findTexts(content::AssetDatabase& assets, const GameProject* project)
    {
        Finder f;
        std::vector<std::pair<std::string, u64>> files;
        for (const u64 id : assets.scripts()) files.emplace_back(assets.pathOf(id), id);
        std::sort(files.begin(), files.end());
        for (const auto& [path, id] : files)
        {
            const content::ScriptAsset* s = assets.script(id);
            if (!s || !path.starts_with("Content/")) continue;
            f.where = std::filesystem::path(path).filename().string();
            if (path.ends_with(".achscript")) f.script(s->source);
            else if (path.ends_with(".achquest")) f.quest(s->source);
            else if (path.ends_with(".achui") || path.ends_with(".achcut") || path.ends_with(".achgraph"))
            {
                const auto j = JsonValue::parse(s->source);
                if (!j) continue;
                if (path.ends_with(".achui")) f.interface_(*j);
                else
                {
                    f.shown(*j);
                    if (path.ends_with(".achcut")) for (const JsonValue& l : (*j)["lines"].asArray()) { f.add(l["who"].asString()); f.add(l["text"].asString()); }
                }
            }
        }
        for (const u64 id : assets.entityClasses())
            if (const content::ClassAsset* c = assets.entityClass(id))
            {
                f.where = c->name;
                if (const auto j = JsonValue::parse(c->json)) f.shown(*j);
            }
        for (const u64 id : assets.sounds())
            if (const auto* s = assets.sound(id); s && s->sound && !s->sound->said.empty()) { f.where = assets.nameOf(id); f.add(s->sound->said); f.add(s->sound->speaker); }
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(assets.contentRoot() + "Content/Scenes", ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (it->path().extension() != ".achscene") continue;
            std::ifstream in(it->path(), std::ios::binary);
            const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
            f.where = it->path().filename().string();
            if (const auto j = JsonValue::parse(text)) f.shown(*j);
        }
        if (project)
        {
            f.where = "Actions";
            for (const platform::InputAction& a : project->input.actions()) f.add(a.label);
        }
        f.where = "Engine";
        for (const char* t : GameScreens::ownTexts()) f.add(t);
        return std::move(f.out);
    }

    // ---- self-test --------------------------------------------------------------------------------------------------------
    std::string checkTexts(std::string& report)
    {
        Texts t;
        Language de{ "de", "Deutsch", { { "Open", "\xC3\x96" "ffnen" }, { "Open##shop", "Offen" }, { "Save", "" } } }, br{ "pt-BR", "Portugues", { { "Open", "Abrir" } } };
        std::string error;
        const auto again = readLanguage(writeLanguage(de), error);
        if (!again || again->texts.size() != 2 || again->name != "Deutsch" || again->texts.at("Open##shop") != "Offen") return "a file of texts does not come back: " + error;
        if (readLanguage("{", error) || readLanguage("{\"format\":\"AcheronTexts\"}", error)) return "a damaged file of texts is read";
        t.set({ "en", "English", {} }, { br, *again });
        if (t.languages().size() != 3 || t.code() != "en" || t.get("Open##shop") != "Open" || t.get("Open") != "Open") return "the language of the game itself is wrong";
        const u32 r = t.revision();
        if (!t.use("de-AT") || t.code() != "de" || t.revision() == r || t.get("Open") != de.texts["Open"] || t.get("Open##shop") != "Offen" || t.get("Save##x") != "Save") return "de-AT does not show German";
        if (!t.use("pt") || t.code() != "pt-BR" || t.get("Open") != "Abrir") return "pt does not find pt-BR";
        t.remember = true;
        (void)t.get("Close"); (void)t.get("12 %");
        if (t.missing.size() != 1 || !t.missing.contains("Close")) return "what has no translation is not noticed";
        if (t.use("fi") || t.code() != "en") return "an unknown language does not lead to the language of the game";
        t.set({ "en", "English", {} }, { Language{ "en", "English", { { "menu.open", "Open" } } } });
        if (t.languages().size() != 1 || t.get("menu.open") != "Open") return "texts of the game's own language are not replaced";
        // The table of a translator, with everything a spreadsheet makes of it.
        const std::vector<FoundText> all{ { "Open", "Hud" }, { "He said \"no\", then\nleft; well", "Talk" }, { "Close", "Hud" } };
        de.texts["He said \"no\", then\nleft; well"] = "Er sagte \"nein\",\ndann ging er";
        Language back{ "de", "Deutsch", {} };
        const auto n = readTable(writeTable(all, de), back, error);
        if (!n || *n != 3 || back.texts != std::map<std::string, std::string, std::less<>>{ { "Open", de.texts["Open"] }, { "Open##shop", "Offen" }, { all[1].text, de.texts[all[1].text] } }) return "a translator's table does not come back: " + error;
        back.texts.clear();
        if (const auto m = readTable("text;where;de\r\nOpen;x;\"Auf; zu\"\r\nClose;x;\r\n", back, error); !m || *m != 1 || back.texts["Open"] != "Auf; zu") return "a table with semicolons is not read";
        if (readTable("a,b\n1,2", back, error) || readTable("text,de\n\"x,y", back, error)) return "a damaged table is read";
        Finder f;
        f.script("property prompt : String = \"Pull\" (label \"Prompt\")\nproperty clip : String = \"Run Fast\"\non start() {\n    say from: \"Who \\\"is\\\" there?\"  // say \"nobody\"\n    \"A friend.\" { say \"Come in.\" }\n    log(\"not this\")\n    setUiValue(\"Hud\", \"text\", translated(\"Hidden Door\"))\n}\n");
        f.quest("title \"The Well\"\nfind: \"Look.\"\n    goal \"Find it\" when a == \"b\"\n");
        const auto has = [&](std::string_view s) { return f.have.contains(s); };
        if (!has("Pull") || !has("Who \"is\" there?") || !has("A friend.") || !has("Come in.") || !has("Hidden Door") || !has("The Well") || !has("Look.") || !has("Find it") || has("not this") || has("Run Fast") || has("b")) return "texts of scripts and quests are not found";
        const std::string here = systemLanguage();
        if (here.size() < 2 || languageName("de") != "Deutsch") return "Windows does not name languages";
        report = std::format("{} texts found in the sample lines, Windows speaks {}", f.out.size(), here);
        return {};
    }
}

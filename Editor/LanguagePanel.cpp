// The "Languages" tab (T25.10): every text of the project a player can see, and what it is in another language. Files are
// Content/Languages/<code>.achtext; a table in and out for translators. Game/Texts.h.
#include "EditorApp.h"
#include <Acheron/Audio/Sounds.h>
#include "GraphCanvas.h"
#include <Acheron/Game/GameSession.h>
#include <Acheron/Game/GameScreens.h>
#include <Acheron/Game/Texts.h>
#include <fstream>

namespace acheron::editor
{
    using ui::Rect;

    struct EditorApp::LanguageEdit
    {
        std::vector<game::FoundText> found;
        std::map<std::string, game::Language> files;  // by code
        std::map<std::string, std::string> saved;     // what is in the file, by code
        std::map<std::string, u32> recorded;          // lines somebody spoke, by code
        std::string open, wanted, search;
        i32 which{ 0 };
        bool looked{ false }, hasKeys{ false };
    };

    namespace
    {
        bool holds(std::string_view text, std::string_view what)
        {
            return std::search(text.begin(), text.end(), what.begin(), what.end(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) != text.end();
        }
        std::string pathFor(const std::string& code) { return game::kLanguageFolder + code + std::string(game::kTextsExtension); }
    }

    void EditorApp::readLanguages()
    {
        LanguageEdit& e = *m_languageEdit;
        for (const u64 id : m_assets->scripts())
        {
            const std::string path = m_assets->pathOf(id);
            const content::ScriptAsset* s = m_assets->script(id);
            if (!s || !path.ends_with(game::kTextsExtension) || !path.starts_with(game::kLanguageFolder)) continue;
            std::string error;
            auto l = game::readLanguage(s->source, error);
            if (!l) { notify(std::format("{}: {}", path, error)); continue; }
            const std::string code = l->code;
            if (e.files.contains(code)) continue;
            e.saved[code] = game::writeLanguage(*l);
            e.files.emplace(code, std::move(*l));
        }
        e.found  = game::findTexts(*m_assets, &m_game->project);
        e.looked = true;
        e.recorded.clear();
        if (!e.files.contains(e.open)) e.open = e.files.empty() ? std::string() : e.files.begin()->first;
    }

    // The game, the interfaces and a package see it from now on; the file waits for Save.
    void EditorApp::useLanguage(const std::string& code)
    {
        const game::Language& l = m_languageEdit->files.at(code);
        content::ScriptAsset s;
        s.name   = code;
        s.path   = pathFor(code);
        s.source = game::writeLanguage(l);
        (void)m_assets->addScript(pathFor(code), std::move(s));
        game::loadLanguages(*m_assets, m_game->project.language);
        (void)game::texts().use(m_playLanguage);
    }

    void EditorApp::saveLanguages()
    {
        if (!m_languageEdit) return;
        for (const auto& [code, l] : m_languageEdit->files)
        {
            const std::string text = game::writeLanguage(l);
            if (m_languageEdit->saved[code] == text) continue;
            const std::filesystem::path disk = std::filesystem::path(m_assets->contentRoot()) / pathFor(code);
            std::error_code ec;
            std::filesystem::create_directories(disk.parent_path(), ec);
            if (!graphWriteFileAtomic(disk.string(), text)) { notify(std::format("Cannot write {}", pathFor(code))); continue; }
            m_languageEdit->saved[code] = text;
            notify(std::format("Saved {}", pathFor(code)));
        }
    }

    bool EditorApp::languagesHaveKeys() const { return m_bottomTab == kLanguageTab && m_languageEdit && m_languageEdit->hasKeys; }

    void EditorApp::drawLanguagePanel(const Rect&)
    {
        if (!m_languageEdit) m_languageEdit = std::make_shared<LanguageEdit>();
        LanguageEdit& e = *m_languageEdit;
        if (!e.looked) readLanguages();
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale, gap = 6.0f * s, listW = 210.0f * s;
        const Rect all = m_ui.contentRegion();
        const platform::InputState& in = m_window->input();
        if (in.mousePressed[0] || in.mousePressed[1]) e.hasKeys = m_ui.isHovering(all);

        // ---- the languages ----
        m_ui.beginPanel("##languages", { all.x, all.y, listW, all.h }, true, ui::rgba(22, 23, 27));
        m_ui.textDim(std::format("Written in {}", game::languageName(m_game->project.language)));
        m_ui.tooltip("Game tab, Levels: \"Written In\"");
        for (const auto& [code, l] : e.files)
        {
            const bool other = e.saved[code] != game::writeLanguage(l);
            if (m_ui.selectable(std::format("{}  {}{}##{}", l.name, code, other ? " *" : "", code), e.open == code)) e.open = code;
        }
        m_ui.spacing();
        (void)m_ui.inputText("Code", e.wanted);
        m_ui.tooltip("de, fr, pt-BR, ja: what Windows calls the language");
        if (m_ui.button("New Language", { m_ui.availableWidth(), 0 }))
        {
            const bool good = e.wanted.size() >= 2 && std::all_of(e.wanted.begin(), e.wanted.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-'; });
            if (!good) notify("Type the code of a language first, like de");
            else
            {
                if (!e.files.contains(e.wanted)) e.files.emplace(e.wanted, game::Language{ e.wanted, game::languageName(e.wanted), {} });
                e.open = std::exchange(e.wanted, {});
                useLanguage(e.open);
            }
        }
        m_ui.spacing();
        std::vector<std::string> names{ "As Written" };
        std::vector<std::string> codes{ "-" };
        for (const auto& [code, l] : e.files) { names.push_back(l.name); codes.push_back(code); }
        i32 now = static_cast<i32>(std::find(codes.begin(), codes.end(), m_playLanguage) - codes.begin());
        if (now >= static_cast<i32>(codes.size())) now = 0;
        if (m_ui.combo("Play In", now, names))
        {
            m_playLanguage = codes[static_cast<usize>(now)];
            m_game->ui().chooseLanguage(m_playLanguage);
        }
        m_ui.tooltip("For play mode here and for the Interface tab. A player chooses in the menu; at first a game takes the language of Windows.");
        m_ui.spacing();
        m_ui.textDim("Voices");
        m_ui.tooltip("T26.13: \"Hello.de.wav\" beside \"Hello.wav\" is the same line in German and is played instead of it. Nothing else has to be changed; a line without a recording is heard as it was written.");
        for (const auto& [code, l] : e.files) 
        {
            if (!e.recorded.contains(code)) e.recorded[code] = audio::recordedLines(*m_assets, code);
            m_ui.textf("{}: {} recorded", l.name, e.recorded[code]);
        }
        m_ui.endPanel();

        const Rect rest{ all.x + listW + gap, all.y, all.w - listW - gap, all.h };
        m_ui.beginPanel("##texts", rest, false, 0);
        const auto it = e.files.find(e.open);
        if (it == e.files.end())
        {
            m_ui.textWrapped("A game is written in one language, and nothing has to be prepared for others: each text is looked up in the file of the language. Type a code on the left, like de, and press New Language; all texts of the project appear here.", st.textDim);
            m_ui.endPanel();
            return;
        }
        game::Language& l = it->second;

        // ---- the row above ----
        const f32 fieldW = 170.0f * s;
        const auto field = [&](const std::string& id, f32 width, std::string& text, bool follow) {
            const Rect box = m_ui.allocate(width, m_ui.frameHeight());
            m_ui.beginPanel(id + "box", { box.x - st.padding, box.y - st.padding, box.w + st.padding * 2, box.h + st.padding * 2 }, false, 0);
            const bool done = follow ? m_ui.searchText(id, text, true) : m_ui.inputText(id, text, true);
            m_ui.endPanel();
            return done;
        };
        (void)field("##searchTexts", fieldW, e.search, true);
        m_ui.tooltip("Shows only texts with these letters");
        m_ui.sameLine(gap);
        static const char* const kWhich[] = { "All", "Not Translated", "Not Used" };
        for (i32 i = 0; i < 3; ++i)
        {
            if (m_ui.button(std::string(e.which == i ? "> " : "") + kWhich[i] + "##which" + std::to_string(i))) e.which = i;
            m_ui.sameLine(gap);
        }
        if (m_ui.button("Look Again")) { e.looked = false; saveInterfaces(); }
        m_ui.tooltip("Finds the texts of interfaces, stories, scripts, classes, sounds and scenes that were saved since.");
        m_ui.sameLine(gap);
        if (m_ui.button("Table for a Translator..."))
            if (auto p = m_window->saveFileDialog(L"Table\0*.csv\0", L"csv"))
            {
                if (!graphWriteFileAtomic(*p, game::writeTable(e.found, l))) notify(std::format("Cannot write {}", *p));
                else notify(std::format("{} texts written", e.found.size()));
            }
        m_ui.tooltip("CSV in UTF-8, for any spreadsheet: the text, where it is, and a column for the language.");
        m_ui.sameLine(gap);
        if (m_ui.button("Read a Table..."))
            if (auto p = m_window->openFileDialog(L"Table\0*.csv;*.txt\0All files\0*.*\0"))
            {
                std::string error;
                std::ifstream f(*p, std::ios::binary);
                const std::string table{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
                const auto n = game::readTable(table, l, error);
                notify(n ? std::format("{} texts read", *n) : error);
                if (n) useLanguage(l.code);
            }
        m_ui.sameLine(gap);
        if (m_ui.button("Save")) saveLanguages();

        // ---- the texts ----
        std::set<std::string_view> known;
        for (const game::FoundText& t : e.found) known.insert(t.text);
        std::vector<std::pair<std::string_view, std::string_view>> rows;
        for (const game::FoundText& t : e.found) if (e.which != 2 && (e.which == 0 || !l.texts.contains(t.text))) rows.emplace_back(t.text, t.where);
        if (e.which != 2) for (const std::string& t : game::texts().missing) if (!known.contains(t) && !l.texts.contains(t)) rows.emplace_back(t, "seen in the game");
        if (e.which != 1) for (const auto& [from, to] : l.texts) if (!known.contains(from)) rows.emplace_back(from, "not found");
        if (!e.search.empty())
            std::erase_if(rows, [&](const auto& r) { const auto t = l.texts.find(r.first); return !holds(r.first, e.search) && !holds(r.second, e.search) && (t == l.texts.end() || !holds(t->second, e.search)); });
        usize done = 0;
        for (const game::FoundText& t : e.found) done += l.texts.contains(t.text);
        m_ui.textDim(std::format("{}: {} of {} texts. An empty field shows the text as it is written. Saved with the scene, too.", l.name, done, e.found.size()));

        // Letters the editor's typeface has not drawn so far.
        std::vector<u32> letters;
        const auto need = [&](std::string_view text) { for (usize i = 0; i < text.size();) { const u32 c = ui::nextCodepoint(text, i); if (c >= 32 && !ui::Font::standard(c) && m_editorLetters.insert(c).second) letters.push_back(c); } };
        for (const auto& [from, to] : l.texts) need(to);
        for (const game::FoundText& t : e.found) need(t.text);
        m_newLetters.insert(m_newLetters.end(), letters.begin(), letters.end());

        m_ui.beginChild("##rows", { 0, 0 }, false);
        const Rect seen = m_ui.contentRegion();
        const f32 wide = m_ui.availableWidth(), rowH = m_ui.frameHeight(), textW = wide * 0.42f, whereW = wide * 0.13f;
        std::string changedText, changedTo;
        bool changed = false;
        for (const auto& [text, where] : rows)
        {
            const Vec2 at = m_ui.cursor();
            if (at.y + rowH < rest.y || at.y > rest.y + rest.h) { (void)m_ui.allocate(wide, rowH); continue; }  // out of sight
            m_ui.pushId(text);
            std::string line(text);
            for (char& c : line) if (c == '\n') c = ' ';
            const Rect a = m_ui.allocate(textW, rowH);
            m_ui.drawText(m_ui.draw(), { a.x, a.y + st.framePadding }, line, st.text, a.right() - gap);
            m_ui.sameLine(0);
            const Rect b = m_ui.allocate(whereW, rowH);
            m_ui.drawText(m_ui.draw(), { b.x, b.y + st.framePadding }, where, st.textDim, b.right() - gap);
            m_ui.sameLine(0);
            const auto t = l.texts.find(text);
            std::string to = t == l.texts.end() ? std::string() : t->second;
            if (field("##to", wide - textW - whereW - st.padding, to, false)) { changed = true; changedText = text; changedTo = std::move(to); }
            m_ui.popId();
        }
        (void)seen;
        m_ui.endChild();
        m_ui.endPanel();
        if (changed)
        {
            if (changedTo.empty()) { if (const auto old = l.texts.find(changedText); old != l.texts.end()) l.texts.erase(old); }
            else l.texts.insert_or_assign(changedText, changedTo);
            useLanguage(l.code);
        }
    }
}

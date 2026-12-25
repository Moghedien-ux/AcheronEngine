#pragma once
// The texts of a game in several languages (T25.10). A game is written in one language; Content/Languages/<code>.achtext says
// what each of its texts is in another. The text itself is the key, so nothing has to be prepared: "Settings" -> "Einstellungen".
// Where one word needs two translations: "Open##door" and "Open##shop"; what is behind ## is never shown.
// Docs/Gameplay/Phase25.md, section T25.10.
#include <Acheron/Core/Types.h>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::game
{
    inline constexpr std::string_view kTextsExtension = ".achtext";
    inline constexpr const char* kLanguageFolder = "Content/Languages/";

    struct Language
    {
        std::string code, name;  // "de", "Deutsch"
        std::map<std::string, std::string, std::less<>> texts;
    };
    [[nodiscard]] std::optional<Language> readLanguage(const std::string& json, std::string& error);
    [[nodiscard]] std::string writeLanguage(const Language& language);
    // For translators: a table that spreadsheets read, "text,where,de" in UTF-8. Back in, empty ones are left out.
    struct FoundText { std::string text, where; };
    [[nodiscard]] std::string writeTable(const std::vector<FoundText>& all, const Language& language);
    [[nodiscard]] std::optional<u32> readTable(std::string_view csv, Language& into, std::string& error);  // how many texts

    class Texts
    {
    public:
        // `source`: the language the game is written in. A file of that language can replace texts, too.
        void set(Language source, std::vector<Language> others);
        [[nodiscard]] const std::vector<Language>& languages() const noexcept { return m_all; }  // the first one is the source
        bool use(std::string_view code);  // "de-AT" finds "de"; false: there is none, and the source is used
        [[nodiscard]] usize current() const noexcept { return m_current; }
        [[nodiscard]] const std::string& code() const noexcept { return m_all[m_current].code; }
        // Holds until the languages change. What has no translation is shown as it is written.
        [[nodiscard]] std::string_view get(std::string_view text) const;
        [[nodiscard]] u32 revision() const noexcept { return m_revision; }

        bool remember{ false };  // the Studio: what was shown and has no translation
        mutable std::set<std::string, std::less<>> missing;

    private:
        std::vector<Language> m_all{ Language{ "en", "English", {} } };
        usize m_current{ 0 };
        u32 m_revision{ 1 };
    };
    [[nodiscard]] Texts& texts();  // of this program: the language is that of the person in front of it. Changed between frames only
    [[nodiscard]] inline std::string tr(std::string_view text) { return std::string(texts().get(text)); }

    [[nodiscard]] std::string systemLanguage();                  // "de-DE", what Windows uses
    [[nodiscard]] std::string languageName(std::string_view code);  // "de" -> "Deutsch", in its own words; the code if Windows does not know it
    u32 scanLanguages(content::AssetDatabase& assets);           // the Studio: files of Content/Languages
    void loadLanguages(content::AssetDatabase& assets, const std::string& source);  // into texts(), from the assets
    // Every text of the project that a player can see, as far as files tell: interfaces, stories, scripts, classes, actions.
    [[nodiscard]] std::vector<FoundText> findTexts(content::AssetDatabase& assets, const struct GameProject* project);

    [[nodiscard]] std::string checkTexts(std::string& report);  // self-test, empty = passed
}

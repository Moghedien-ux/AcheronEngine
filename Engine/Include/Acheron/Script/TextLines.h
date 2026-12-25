#pragma once
// Reading the small text files of the engine line by line: plans (.achplan, T24.2) and quests (.achquest, T24.3).
#include <Acheron/Core/Types.h>
#include <cctype>
#include <string_view>
#include <vector>

namespace acheron::script::lines
{
    [[nodiscard]] inline bool letter(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
    [[nodiscard]] inline std::string_view trim(std::string_view s)
    {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    }

    // Calls fn(i) for every character outside of quotes and brackets; it returns true to stop. npos = it never did.
    template <typename F>
    [[nodiscard]] usize scan(std::string_view s, F&& fn, usize from = 0)
    {
        i32 open = 0;
        bool quoted = false;
        for (usize i = from; i < s.size(); ++i)
        {
            const char c = s[i];
            if (quoted) { if (c == '\\') ++i; else if (c == '"') quoted = false; continue; }
            if (c == '"') { quoted = true; continue; }
            if (c == ')' || c == ']') { if (--open < 0 && fn(i)) return i; continue; }
            if (open <= 0 && fn(i)) return i;
            if (c == '(' || c == '[') ++open;
        }
        return std::string_view::npos;
    }

    [[nodiscard]] inline std::vector<std::string_view> split(std::string_view s)
    {
        std::vector<std::string_view> out;
        for (usize from = 0;;)
        {
            const usize comma = scan(s, [&](usize i) { return s[i] == ','; }, from);
            out.push_back(trim(s.substr(from, comma == std::string_view::npos ? comma : comma - from)));
            if (comma == std::string_view::npos) return out;
            from = comma + 1;
        }
    }

    [[nodiscard]] inline std::string_view withoutComment(std::string_view text)
    {
        bool quoted = false;
        for (usize i = 0; i + 1 < text.size(); ++i)
        {
            if (quoted && text[i] == '\\') { ++i; continue; }
            if (text[i] == '"') quoted = !quoted;
            if (!quoted && text[i] == '/' && text[i + 1] == '/') return text.substr(0, i);
        }
        return text;
    }

    // Calls fn(line, number) for every line; it returns false to stop, and so does this.
    template <typename F>
    bool each(std::string_view text, F&& fn)
    {
        if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
        u32 number = 0;
        for (usize at = 0; at <= text.size();)
        {
            const usize end = (std::min)(text.find('\n', at), text.size());
            if (!fn(text.substr(at, end - at), ++number)) return false;
            at = end + 1;
        }
        return true;
    }
}

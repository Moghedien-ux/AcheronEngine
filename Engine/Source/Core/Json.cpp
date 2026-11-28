#include <Acheron/Core/Json.h>
#include <cctype>
#include <cstdlib>

namespace acheron
{
    namespace
    {
        class JsonParser
        {
        public:
            explicit JsonParser(std::string_view src) : m_src(src) {}

            Result<JsonValue> parseRoot()
            {
                skipWs();
                auto val = parseValue();
                if (!val) return val;
                skipWs();
                return val;
            }

        private:
            void skipWs() noexcept
            {
                while (m_pos < m_src.size() && std::isspace(static_cast<unsigned char>(m_src[m_pos])))
                    ++m_pos;
            }

            bool consume(char c) noexcept
            {
                skipWs();
                if (m_pos < m_src.size() && m_src[m_pos] == c)
                {
                    ++m_pos;
                    return true;
                }
                return false;
            }

            Result<JsonValue> parseValue()
            {
                skipWs();
                if (m_pos >= m_src.size()) return std::unexpected("Unexpected end of JSON input.");
                const char c = m_src[m_pos];
                if (c == '{') return parseObject();
                if (c == '[') return parseArray();
                if (c == '"') return parseStringValue();
                if (c == 't' && m_src.substr(m_pos, 4) == "true")  { m_pos += 4; return JsonValue(true); }
                if (c == 'f' && m_src.substr(m_pos, 5) == "false") { m_pos += 5; return JsonValue(false); }
                if (c == 'n' && m_src.substr(m_pos, 4) == "null")  { m_pos += 4; return JsonValue(nullptr); }
                if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
                return std::unexpected(std::string("Unexpected JSON token: ") + c);
            }

            Result<std::string> parseStringRaw()
            {
                skipWs();
                if (m_pos >= m_src.size() || m_src[m_pos] != '"')
                    return std::unexpected("Expected '\"' in JSON string.");
                ++m_pos;
                std::string out;
                while (m_pos < m_src.size())
                {
                    const char c = m_src[m_pos++];
                    if (c == '"') return out;
                    if (c == '\\' && m_pos < m_src.size())
                    {
                        const char esc = m_src[m_pos++];
                        switch (esc)
                        {
                            case '"':  out.push_back('"'); break;
                            case '\\': out.push_back('\\'); break;
                            case '/':  out.push_back('/'); break;
                            case 'b':  out.push_back('\b'); break;
                            case 'f':  out.push_back('\f'); break;
                            case 'n':  out.push_back('\n'); break;
                            case 'r':  out.push_back('\r'); break;
                            case 't':  out.push_back('\t'); break;
                            case 'u':
                                if (m_pos + 4 <= m_src.size()) m_pos += 4;
                                out.push_back('?');
                                break;
                            default: out.push_back(esc); break;
                        }
                    }
                    else
                    {
                        out.push_back(c);
                    }
                }
                return std::unexpected("Unterminated JSON string.");
            }

            Result<JsonValue> parseStringValue()
            {
                auto s = parseStringRaw();
                if (!s) return std::unexpected(s.error());
                return JsonValue(std::move(*s));
            }

            Result<JsonValue> parseNumber()
            {
                const usize start = m_pos;
                if (m_src[m_pos] == '-') ++m_pos;
                while (m_pos < m_src.size() && std::isdigit(static_cast<unsigned char>(m_src[m_pos]))) ++m_pos;
                if (m_pos < m_src.size() && m_src[m_pos] == '.')
                {
                    ++m_pos;
                    while (m_pos < m_src.size() && std::isdigit(static_cast<unsigned char>(m_src[m_pos]))) ++m_pos;
                }
                if (m_pos < m_src.size() && (m_src[m_pos] == 'e' || m_src[m_pos] == 'E'))
                {
                    ++m_pos;
                    if (m_pos < m_src.size() && (m_src[m_pos] == '+' || m_src[m_pos] == '-')) ++m_pos;
                    while (m_pos < m_src.size() && std::isdigit(static_cast<unsigned char>(m_src[m_pos]))) ++m_pos;
                }
                const std::string numStr(m_src.substr(start, m_pos - start));
                char* endPtr = nullptr;
                const f64 val = std::strtod(numStr.c_str(), &endPtr);
                if (endPtr == numStr.c_str()) return std::unexpected("Invalid JSON number: " + numStr);
                return JsonValue(val);
            }

            Result<JsonValue> parseArray()
            {
                ++m_pos; // '['
                JsonValue::Array arr;
                skipWs();
                if (consume(']')) return JsonValue(std::move(arr));
                while (true)
                {
                    auto elem = parseValue();
                    if (!elem) return elem;
                    arr.push_back(std::move(*elem));
                    if (consume(',')) continue;
                    if (consume(']')) break;
                    return std::unexpected("Expected ',' or ']' in JSON array.");
                }
                return JsonValue(std::move(arr));
            }

            Result<JsonValue> parseObject()
            {
                ++m_pos; // '{'
                JsonValue::Object obj;
                skipWs();
                if (consume('}')) return JsonValue(std::move(obj));
                while (true)
                {
                    auto key = parseStringRaw();
                    if (!key) return std::unexpected(key.error());
                    if (!consume(':')) return std::unexpected("Expected ':' after JSON key.");
                    auto val = parseValue();
                    if (!val) return val;
                    obj.emplace(std::move(*key), std::move(*val));
                    if (consume(',')) continue;
                    if (consume('}')) break;
                    return std::unexpected("Expected ',' or '}' in JSON object.");
                }
                return JsonValue(std::move(obj));
            }

            std::string_view m_src;
            usize m_pos{ 0 };
        };
    }

    Result<JsonValue> JsonValue::parse(std::string_view text)
    {
        JsonParser parser(text);
        return parser.parseRoot();
    }
}

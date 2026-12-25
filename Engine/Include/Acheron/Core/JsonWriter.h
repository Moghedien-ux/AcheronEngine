#pragma once

#include <Acheron/Core/Json.h>
#include <cmath>
#include <cstdio>
#include <string>

namespace acheron
{
    // Serializes a JsonValue (counterpart of JsonValue::parse).
    namespace json
    {
        inline void escapeInto(std::string& out, const std::string& s)
        {
            out.push_back('"');
            for (const char ch : s)
            {
                const auto c = static_cast<unsigned char>(ch);
                switch (c)
                {
                    case '"':  out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20)
                        {
                            char buf[8];
                            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                            out += buf;
                        }
                        else
                        {
                            out.push_back(ch);
                        }
                }
            }
            out.push_back('"');
        }

        inline void writeInto(std::string& out, const JsonValue& v, bool pretty, int indent)
        {
            auto newline = [&](int level) {
                if (!pretty) return;
                out.push_back('\n');
                out.append(static_cast<usize>(level) * 2, ' ');
            };

            if (v.isNull()) { out += "null"; return; }
            if (v.isBool()) { out += v.asBool() ? "true" : "false"; return; }
            if (v.isNumber())
            {
                const f64 n = v.asNumber();
                char buf[32];
                if (std::isfinite(n) && n == std::floor(n) && std::fabs(n) < 1e15) std::snprintf(buf, sizeof(buf), "%.0f", n);
                else if (std::isfinite(n) && static_cast<f64>(static_cast<f32>(n)) == n) std::snprintf(buf, sizeof(buf), "%.9g", n);  // a float: 9 digits round-trip
                else if (std::isfinite(n)) std::snprintf(buf, sizeof(buf), "%.17g", n);  // T10.1: doubles (positions far out) keep every digit
                else std::snprintf(buf, sizeof(buf), "0");
                out += buf;
                return;
            }
            if (v.isString()) { escapeInto(out, v.asString()); return; }
            if (v.isArray())
            {
                const auto& a = v.asArray();
                out.push_back('[');
                for (usize i = 0; i < a.size(); ++i)
                {
                    if (i) out.push_back(',');
                    newline(indent + 1);
                    writeInto(out, a[i], pretty, indent + 1);
                }
                if (!a.empty()) newline(indent);
                out.push_back(']');
                return;
            }
            const auto& o = v.asObject();
            out.push_back('{');
            bool first = true;
            for (const auto& [k, val] : o)
            {
                if (!first) out.push_back(',');
                first = false;
                newline(indent + 1);
                escapeInto(out, k);
                out += pretty ? ": " : ":";
                writeInto(out, val, pretty, indent + 1);
            }
            if (!o.empty()) newline(indent);
            out.push_back('}');
        }

        [[nodiscard]] inline std::string write(const JsonValue& v, bool pretty = true)
        {
            std::string out;
            writeInto(out, v, pretty, 0);
            return out;
        }
    }
}

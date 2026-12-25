#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Hero.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <unordered_set>

namespace acheron::anim
{
    using namespace content;

    // =================================================================================
    // Enum helpers
    // =================================================================================
    const char* paramTypeName(AnimGraphParamType t) noexcept
    {
        switch (t)
        {
            case AnimGraphParamType::Float:   return "Float";
            case AnimGraphParamType::Bool:    return "Bool";
            case AnimGraphParamType::Int:     return "Int";
            case AnimGraphParamType::Trigger: return "Trigger";
        }
        return "Float";
    }

    const char* stateKindName(AnimStateKind k) noexcept
    {
        switch (k)
        {
            case AnimStateKind::Empty:    return "Empty";
            case AnimStateKind::Clip:     return "Clip";
            case AnimStateKind::Blend1D:  return "Blend1D";
            case AnimStateKind::Blend2D:  return "Blend2D";
            case AnimStateKind::SubGraph: return "SubGraph";
            case AnimStateKind::Match:    return "Match";
        }
        return "Clip";
    }

    const char* transitionCurveName(AnimTransitionCurve c) noexcept
    {
        switch (c)
        {
            case AnimTransitionCurve::Linear:     return "Linear";
            case AnimTransitionCurve::SmoothStep: return "SmoothStep";
            case AnimTransitionCurve::EaseIn:     return "EaseIn";
            case AnimTransitionCurve::EaseOut:    return "EaseOut";
            case AnimTransitionCurve::Cubic:      return "Cubic";
            case AnimTransitionCurve::Inertial:   return "Inertial";
        }
        return "SmoothStep";
    }

    const char* interruptModeName(AnimInterruptMode m) noexcept
    {
        switch (m)
        {
            case AnimInterruptMode::None:    return "None";
            case AnimInterruptMode::Current: return "Current";
            case AnimInterruptMode::Next:    return "Next";
            case AnimInterruptMode::Both:    return "Both";
        }
        return "Current";
    }

    namespace
    {
        bool parseParamType(std::string_view s, AnimGraphParamType& out) noexcept
        {
            if (s == "Float" || s == "float" || s == "Number") { out = AnimGraphParamType::Float; return true; }
            if (s == "Bool" || s == "bool")                    { out = AnimGraphParamType::Bool; return true; }
            if (s == "Int" || s == "int")                      { out = AnimGraphParamType::Int; return true; }
            if (s == "Trigger" || s == "trigger")              { out = AnimGraphParamType::Trigger; return true; }
            return false;
        }

        bool parseStateKind(std::string_view s, AnimStateKind& out) noexcept
        {
            if (s == "Empty" || s == "None")                   { out = AnimStateKind::Empty; return true; }
            if (s == "Clip")                                   { out = AnimStateKind::Clip; return true; }
            if (s == "Blend1D")                                { out = AnimStateKind::Blend1D; return true; }
            if (s == "Blend2D")                                { out = AnimStateKind::Blend2D; return true; }
            if (s == "SubGraph" || s == "Graph")               { out = AnimStateKind::SubGraph; return true; }
            if (s == "Match" || s == "MotionMatching")         { out = AnimStateKind::Match; return true; }
            return false;
        }

        bool parseCurve(std::string_view s, AnimTransitionCurve& out) noexcept
        {
            if (s == "Linear")                                 { out = AnimTransitionCurve::Linear; return true; }
            if (s == "SmoothStep" || s == "Smooth")            { out = AnimTransitionCurve::SmoothStep; return true; }
            if (s == "EaseIn")                                 { out = AnimTransitionCurve::EaseIn; return true; }
            if (s == "EaseOut")                                { out = AnimTransitionCurve::EaseOut; return true; }
            if (s == "Cubic")                                  { out = AnimTransitionCurve::Cubic; return true; }
            if (s == "Inertial")                               { out = AnimTransitionCurve::Inertial; return true; }
            return false;
        }

        bool parseInterrupt(std::string_view s, AnimInterruptMode& out) noexcept
        {
            if (s == "None")                                   { out = AnimInterruptMode::None; return true; }
            if (s == "Current")                                { out = AnimInterruptMode::Current; return true; }
            if (s == "Next")                                   { out = AnimInterruptMode::Next; return true; }
            if (s == "Both")                                   { out = AnimInterruptMode::Both; return true; }
            return false;
        }

        std::string jsonStr(const JsonValue& j, std::string_view fallback)
        {
            return j.isString() ? j.asString() : std::string(fallback);
        }

        void copyUnknown(const JsonValue::Object& src, JsonValue::Object& dst, std::initializer_list<std::string_view> known)
        {
            dst.clear();
            for (const auto& [k, v] : src)
            {
                bool isKnown = false;
                for (std::string_view kn : known) if (k == kn) { isKnown = true; break; }
                if (!isKnown) dst[k] = v;
            }
        }

        void mergeUnknown(JsonValue::Object& dst, const JsonValue::Object& extra)
        {
            for (const auto& [k, v] : extra)
                if (!dst.contains(k)) dst[k] = v;
        }

        f32 evalCurveAlpha(AnimTransitionCurve curve, f32 u) noexcept
        {
            u = std::clamp(u, 0.0f, 1.0f);
            switch (curve)
            {
                case AnimTransitionCurve::Linear:     return u;
                case AnimTransitionCurve::SmoothStep: return u * u * (3.0f - 2.0f * u);
                case AnimTransitionCurve::EaseIn:     return u * u;
                case AnimTransitionCurve::EaseOut:    return 1.0f - (1.0f - u) * (1.0f - u);
                case AnimTransitionCurve::Cubic:      return u < 0.5f ? 4.0f * u * u * u : 1.0f - std::pow(-2.0f * u + 2.0f, 3.0f) * 0.5f;
                case AnimTransitionCurve::Inertial:   return u * u * (3.0f - 2.0f * u);
            }
            return u;
        }

        f32 wrap01(f32 x) noexcept
        {
            if (!std::isfinite(x)) return 0.0f;
            x = std::fmod(x, 1.0f);
            return x < 0.0f ? x + 1.0f : x;
        }

        RootMotionDelta blendRm(const RootMotionDelta& a, const RootMotionDelta& b, f32 alpha) noexcept
        {
            if (!a.valid && !b.valid) return {};
            const Vec3 ta = a.valid ? a.translation : Vec3{};
            const Vec3 tb = b.valid ? b.translation : Vec3{};
            const Quat ra = a.valid ? a.rotation : Quat::identity();
            const Quat rb = b.valid ? b.rotation : Quat::identity();
            return { Vec3::lerp(ta, tb, alpha), Quat::slerp(ra, rb, alpha), true };
        }

        bool isTruthy(const CondVal& v) noexcept
        {
            return v.isStr ? (v.strHash != 0u) : (std::abs(v.num) > 1e-6f);
        }

        bool condEquals(const CondVal& a, const CondVal& b) noexcept
        {
            if (a.isStr || b.isStr) return a.isStr && b.isStr && a.strHash == b.strHash;
            return std::abs(a.num - b.num) < 1e-4f;
        }

        constexpr u32 kCondStack = 32;

        bool evalConditionOps(const CompiledAnimGraph& g, u32 first, u32 count,
                              const std::vector<f32>& params,
                              const std::vector<CondVal>& props,
                              const std::vector<CondVal>& facts) noexcept
        {
            if (count == 0) return true;
            CondVal stack[kCondStack]{};
            u32 sp = 0;
            const u32 end = (std::min)(first + count, static_cast<u32>(g.condOps.size()));
            for (u32 i = first; i < end; ++i)
            {
                const CondOp& op = g.condOps[i];
                switch (op.kind)
                {
                    case CondOpKind::PushConstNum:
                        if (sp < kCondStack) stack[sp++] = CondVal::fromNumber(op.value);
                        break;
                    case CondOpKind::PushConstStr:
                        if (sp < kCondStack) stack[sp++] = CondVal{ 0.0f, op.index, true };
                        break;
                    case CondOpKind::PushParam:
                        if (sp < kCondStack) stack[sp++] = CondVal::fromNumber(op.index < params.size() ? params[op.index] : 0.0f);
                        break;
                    case CondOpKind::PushProp:
                        if (sp < kCondStack) stack[sp++] = op.index < props.size() ? props[op.index] : CondVal{};
                        break;
                    case CondOpKind::PushFact:
                        if (sp < kCondStack) stack[sp++] = op.index < facts.size() ? facts[op.index] : CondVal{};
                        break;
                    case CondOpKind::Not:
                        if (sp >= 1) stack[sp - 1] = CondVal::fromBool(!isTruthy(stack[sp - 1]));
                        break;
                    case CondOpKind::CmpGt:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(a.num > b.num); }
                        break;
                    case CondOpKind::CmpGe:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(a.num >= b.num); }
                        break;
                    case CondOpKind::CmpLt:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(a.num < b.num); }
                        break;
                    case CondOpKind::CmpLe:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(a.num <= b.num); }
                        break;
                    case CondOpKind::CmpEq:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(condEquals(a, b)); }
                        break;
                    case CondOpKind::CmpNe:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(!condEquals(a, b)); }
                        break;
                    case CondOpKind::And:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(isTruthy(a) && isTruthy(b)); }
                        break;
                    case CondOpKind::Or:
                        if (sp >= 2) { const CondVal b = stack[--sp], a = stack[--sp]; stack[sp++] = CondVal::fromBool(isTruthy(a) || isTruthy(b)); }
                        break;
                }
            }
            return sp > 0 && isTruthy(stack[sp - 1]);
        }

        // ---- Condition parser (parameters, prop.<name>, fact.<name>, and/or/not, comparisons) ----
        struct CondTok
        {
            enum Kind : u8 { End, Ident, Number, String, LParen, RParen, LBracket, RBracket, Dot, Not, And, Or, Gt, Ge, Lt, Le, Eq, Ne } kind{ End };
            std::string text;
            f32 num{ 0.0f };
        };

        bool lexCondition(std::string_view src, std::vector<CondTok>& out, std::string& err)
        {
            out.clear();
            usize i = 0;
            const usize n = src.size();
            while (i < n)
            {
                const char c = src[i];
                if (std::isspace(static_cast<u8>(c))) { ++i; continue; }
                if (c == '(') { out.push_back({ CondTok::LParen, "(" }); ++i; continue; }
                if (c == ')') { out.push_back({ CondTok::RParen, ")" }); ++i; continue; }
                if (c == '[') { out.push_back({ CondTok::LBracket, "[" }); ++i; continue; }
                if (c == ']') { out.push_back({ CondTok::RBracket, "]" }); ++i; continue; }
                if (c == '.') { out.push_back({ CondTok::Dot, "." }); ++i; continue; }
                if (c == '&' && i + 1 < n && src[i + 1] == '&') { out.push_back({ CondTok::And, "&&" }); i += 2; continue; }
                if (c == '|' && i + 1 < n && src[i + 1] == '|') { out.push_back({ CondTok::Or, "||" }); i += 2; continue; }
                if (c == '=' && i + 1 < n && src[i + 1] == '=') { out.push_back({ CondTok::Eq, "==" }); i += 2; continue; }
                if (c == '!' && i + 1 < n && src[i + 1] == '=') { out.push_back({ CondTok::Ne, "!=" }); i += 2; continue; }
                if (c == '>' && i + 1 < n && src[i + 1] == '=') { out.push_back({ CondTok::Ge, ">=" }); i += 2; continue; }
                if (c == '<' && i + 1 < n && src[i + 1] == '=') { out.push_back({ CondTok::Le, "<=" }); i += 2; continue; }
                if (c == '!') { out.push_back({ CondTok::Not, "!" }); ++i; continue; }
                if (c == '>') { out.push_back({ CondTok::Gt, ">" }); ++i; continue; }
                if (c == '<') { out.push_back({ CondTok::Lt, "<" }); ++i; continue; }
                if (c == '"' || c == '\'')
                {
                    const char q = c;
                    ++i;
                    std::string s;
                    while (i < n && src[i] != q)
                    {
                        if (src[i] == '\\' && i + 1 < n) { ++i; s.push_back(src[i++]); }
                        else s.push_back(src[i++]);
                    }
                    if (i >= n) { err = "unterminated string literal in condition"; return false; }
                    ++i;
                    out.push_back({ CondTok::String, std::move(s) });
                    continue;
                }
                const bool negNum = (c == '-' && i + 1 < n && (std::isdigit(static_cast<u8>(src[i + 1])) || src[i + 1] == '.'));
                if (std::isdigit(static_cast<u8>(c)) || negNum)
                {
                    const usize start = i;
                    if (negNum) ++i;
                    bool hasDot = false;
                    while (i < n && (std::isdigit(static_cast<u8>(src[i])) || (src[i] == '.' && !hasDot)))
                    {
                        if (src[i] == '.') hasDot = true;
                        ++i;
                    }
                    std::string numStr(src.substr(start, i - start));
                    char* stop = nullptr;
                    const f32 v = std::strtof(numStr.c_str(), &stop);
                    if (stop == numStr.c_str() || !std::isfinite(v))
                    {
                        err = std::format("invalid number '{}'", numStr);
                        return false;
                    }
                    out.push_back({ CondTok::Number, std::move(numStr), v });
                    continue;
                }
                if (std::isalpha(static_cast<u8>(c)) || c == '_')
                {
                    const usize start = i;
                    while (i < n && (std::isalnum(static_cast<u8>(src[i])) || src[i] == '_')) ++i;
                    std::string id(src.substr(start, i - start));
                    if (id == "and" || id == "AND")      out.push_back({ CondTok::And, std::move(id) });
                    else if (id == "or" || id == "OR")   out.push_back({ CondTok::Or, std::move(id) });
                    else if (id == "not" || id == "NOT") out.push_back({ CondTok::Not, std::move(id) });
                    else out.push_back({ CondTok::Ident, std::move(id) });
                    continue;
                }
                err = std::format("unexpected character '{}' in condition", c);
                return false;
            }
            out.push_back({ CondTok::End, "" });
            return true;
        }

        class CondParser
        {
        public:
            CondParser(const std::vector<CondTok>& toks,
                       const CompiledAnimGraph& g,
                       std::vector<std::string>& propRefs,
                       std::vector<std::string>& factRefs,
                       std::vector<CondOp>& outOps,
                       std::vector<u32>& outTriggers)
                : m_toks(toks), m_g(g), m_propRefs(propRefs), m_factRefs(factRefs), m_ops(outOps), m_triggers(outTriggers) {}

            bool parse(std::string& err)
            {
                if (!parseOr(err)) return false;
                if (cur().kind != CondTok::End)
                {
                    err = std::format("unexpected token '{}' in condition", cur().text);
                    return false;
                }
                return true;
            }

        private:
            const CondTok& cur() const noexcept { return m_toks[m_pos]; }
            void advance() noexcept { if (m_pos + 1 < m_toks.size()) ++m_pos; }

            static u32 intern(std::vector<std::string>& list, const std::string& key)
            {
                for (usize i = 0; i < list.size(); ++i) if (list[i] == key) return static_cast<u32>(i);
                list.push_back(key);
                return static_cast<u32>(list.size() - 1);
            }

            bool parseOr(std::string& err)
            {
                if (!parseAnd(err)) return false;
                while (cur().kind == CondTok::Or)
                {
                    advance();
                    if (!parseAnd(err)) return false;
                    m_ops.push_back({ CondOpKind::Or });
                }
                return true;
            }

            bool parseAnd(std::string& err)
            {
                if (!parseUnary(err)) return false;
                while (cur().kind == CondTok::And)
                {
                    advance();
                    if (!parseUnary(err)) return false;
                    m_ops.push_back({ CondOpKind::And });
                }
                return true;
            }

            bool parseUnary(std::string& err)
            {
                struct Deeper { u32& n; explicit Deeper(u32& d) : n(++d) {} ~Deeper() { --n; } } deeper(m_depth);
                if (m_depth > 64) { err = "condition is nested too deeply"; return false; }
                if (cur().kind == CondTok::Not)
                {
                    advance();
                    m_negated = !m_negated;
                    const bool ok = parseUnary(err);
                    m_negated = !m_negated;
                    if (!ok) return false;
                    m_ops.push_back({ CondOpKind::Not });
                    return true;
                }
                return parseCmp(err);
            }

            bool parseCmp(std::string& err)
            {
                if (!parsePrimary(err)) return false;
                const CondTok::Kind k = cur().kind;
                CondOpKind op = CondOpKind::CmpEq;
                if (k == CondTok::Gt) op = CondOpKind::CmpGt;
                else if (k == CondTok::Ge) op = CondOpKind::CmpGe;
                else if (k == CondTok::Lt) op = CondOpKind::CmpLt;
                else if (k == CondTok::Le) op = CondOpKind::CmpLe;
                else if (k == CondTok::Eq) op = CondOpKind::CmpEq;
                else if (k == CondTok::Ne) op = CondOpKind::CmpNe;
                else return true;
                advance();
                if (!parsePrimary(err)) return false;
                m_ops.push_back({ op });
                return true;
            }

            bool parsePrimary(std::string& err)
            {
                if (cur().kind == CondTok::LParen)
                {
                    advance();
                    if (!parseOr(err)) return false;
                    if (cur().kind != CondTok::RParen) { err = "expected ')' in condition"; return false; }
                    advance();
                    return true;
                }
                if (cur().kind == CondTok::Number)
                {
                    m_ops.push_back({ CondOpKind::PushConstNum, 0u, cur().num });
                    advance();
                    return true;
                }
                if (cur().kind == CondTok::String)
                {
                    m_ops.push_back({ CondOpKind::PushConstStr, morphHash(cur().text), 0.0f });
                    advance();
                    return true;
                }
                if (cur().kind == CondTok::Ident)
                {
                    const std::string name = cur().text;
                    advance();
                    if (name == "true")  { m_ops.push_back({ CondOpKind::PushConstNum, 0u, 1.0f }); return true; }
                    if (name == "false") { m_ops.push_back({ CondOpKind::PushConstNum, 0u, 0.0f }); return true; }

                    if ((name == "prop" || name == "property" || name == "fact") &&
                        (cur().kind == CondTok::Dot || cur().kind == CondTok::LBracket))
                    {
                        const bool isFact = (name == "fact");
                        std::string refName;
                        if (cur().kind == CondTok::LBracket)
                        {
                            advance();
                            if (cur().kind != CondTok::String) { err = std::format("expected quoted name inside {}[...]", name); return false; }
                            refName = cur().text;
                            advance();
                            if (cur().kind != CondTok::RBracket) { err = std::format("expected ']' after {}[\"{}\"", name, refName); return false; }
                            advance();
                        }
                        else
                        {
                            // Allow dotted names such as fact.quest.bridge.done
                            while (cur().kind == CondTok::Dot)
                            {
                                advance();
                                if (cur().kind != CondTok::Ident) { err = std::format("expected identifier after '{}.'", name); return false; }
                                if (!refName.empty()) refName.push_back('.');
                                refName += cur().text;
                                advance();
                            }
                        }
                        if (refName.empty()) { err = std::format("empty {} reference", name); return false; }
                        const u32 idx = isFact ? intern(m_factRefs, refName) : intern(m_propRefs, refName);
                        m_ops.push_back({ isFact ? CondOpKind::PushFact : CondOpKind::PushProp, idx, 0.0f });
                        return true;
                    }

                    const u32 idx = m_g.findParam(name);
                    if (idx == kInvalidIndex)
                    {
                        err = std::format("unknown parameter '{}'", name);
                        return false;
                    }
                    m_ops.push_back({ CondOpKind::PushParam, idx, 0.0f });
                    if (m_g.params[idx].type == AnimGraphParamType::Trigger && !m_negated)
                    {
                        if (std::find(m_triggers.begin(), m_triggers.end(), idx) == m_triggers.end())
                            m_triggers.push_back(idx);
                    }
                    return true;
                }
                err = std::format("unexpected token '{}' in condition", cur().kind == CondTok::End ? "<end>" : cur().text);
                return false;
            }

            const std::vector<CondTok>& m_toks;
            const CompiledAnimGraph& m_g;
            std::vector<std::string>& m_propRefs;
            std::vector<std::string>& m_factRefs;
            std::vector<CondOp>& m_ops;
            std::vector<u32>& m_triggers;
            usize m_pos{ 0 };
            bool m_negated{ false };
            u32 m_depth{ 0 };
        };

        // How many values a condition holds at once
        u32 stackOf(const std::vector<CondOp>& ops, u32 first)
        {
            i32 n = 0, most = 0;
            for (usize i = first; i < ops.size(); ++i)
            {
                if (ops[i].kind <= CondOpKind::PushFact) most = (std::max)(most, ++n);
                else if (ops[i].kind != CondOpKind::Not) --n;
            }
            return static_cast<u32>(most);
        }
    }

    // =================================================================================
    // Authoring Document Helpers & Lossless JSON Codec
    // =================================================================================
    AnimGraphStateDef* AnimGraphDoc::findState(usize layerIdx, u32 id) noexcept
    {
        if (layerIdx >= layers.size()) return nullptr;
        for (auto& s : layers[layerIdx].states) if (s.id == id) return &s;
        return nullptr;
    }

    const AnimGraphStateDef* AnimGraphDoc::findState(usize layerIdx, u32 id) const noexcept
    {
        return const_cast<AnimGraphDoc*>(this)->findState(layerIdx, id);
    }

    AnimGraphTransitionDef* AnimGraphDoc::findTransition(usize layerIdx, u32 id) noexcept
    {
        if (layerIdx >= layers.size()) return nullptr;
        for (auto& t : layers[layerIdx].transitions) if (t.id == id) return &t;
        return nullptr;
    }

    const AnimGraphTransitionDef* AnimGraphDoc::findTransition(usize layerIdx, u32 id) const noexcept
    {
        return const_cast<AnimGraphDoc*>(this)->findTransition(layerIdx, id);
    }

    bool readAnimGraph(const std::string& jsonText, AnimGraphDoc& outDoc, std::string& outError)
    {
        outDoc = {};
        outError.clear();
        auto parsed = JsonValue::parse(jsonText);
        if (!parsed || !parsed->isObject())
        {
            outError = parsed ? "root of .achanimgraph must be a JSON object" : ("JSON parse error: " + parsed.error());
            return false;
        }
        const JsonValue& root = *parsed;
        if (const std::string fmt = root["format"].asString(); !fmt.empty() && fmt != kAnimGraphFormat)
        {
            outError = std::format("unexpected format '{}' (expected '{}')", fmt, kAnimGraphFormat);
            return false;
        }
        outDoc.version = root["version"].asUint(kAnimGraphVersion);
        if (outDoc.version == 0 || outDoc.version > kAnimGraphVersion)
        {
            outError = std::format("unsupported animation graph version {} (supported: 1..{})", outDoc.version, kAnimGraphVersion);
            return false;
        }
        outDoc.name   = jsonStr(root["name"], "AnimGraph");
        outDoc.nextId = (std::max)(1u, root["nextId"].asUint(1u));
        copyUnknown(root.asObject(), outDoc.extra, { "format", "version", "name", "nextId", "parameters", "layers" });

        // Parameters
        if (root.contains("parameters"))
        {
            if (!root["parameters"].isArray()) { outError = "'parameters' must be a JSON array"; return false; }
            for (const JsonValue& pj : root["parameters"].asArray())
            {
                if (!pj.isObject()) { outError = "parameter entry must be a JSON object"; return false; }
                AnimGraphParamDef p{};
                p.name = pj["name"].asString();
                if (p.name.empty()) { outError = "parameter has an empty name"; return false; }
                const std::string tStr = jsonStr(pj["type"], "Float");
                if (!parseParamType(tStr, p.type))
                {
                    outError = std::format("parameter '{}' has unknown type '{}'", p.name, tStr);
                    return false;
                }
                if (pj["default"].isBool()) p.defaultValue = pj["default"].asBool() ? 1.0f : 0.0f;
                else p.defaultValue = pj["default"].asFloat(0.0f);
                p.min = pj["min"].asFloat(0.0f);
                p.max = pj["max"].asFloat(p.type == AnimGraphParamType::Bool || p.type == AnimGraphParamType::Trigger ? 1.0f : 10.0f);
                if (!std::isfinite(p.defaultValue) || !std::isfinite(p.min) || !std::isfinite(p.max))
                {
                    outError = std::format("parameter '{}' has non-finite value/range", p.name);
                    return false;
                }
                copyUnknown(pj.asObject(), p.extra, { "name", "type", "default", "min", "max" });
                outDoc.parameters.push_back(std::move(p));
            }
        }

        // Layers
        if (!root.contains("layers") || !root["layers"].isArray())
        {
            outError = "missing 'layers' array";
            return false;
        }
        u32 maxSeenId = 0;
        for (const JsonValue& lj : root["layers"].asArray())
        {
            if (!lj.isObject()) { outError = "layer entry must be a JSON object"; return false; }
            AnimGraphLayerDef layer{};
            layer.name              = jsonStr(lj["name"], "Base");
            layer.mask              = lj["mask"].asString();
            layer.weight            = lj["weight"].asFloat(1.0f);
            layer.additive          = lj["additive"].asBool(false);
            layer.referenceClip     = lj["referenceClip"].asString();
            layer.referenceTime     = lj["referenceTime"].asFloat(0.0f);
            layer.referenceFromRest = lj["referenceFromRest"].asBool(true);
            if (lj.contains("entryState") && !lj["entryState"].isString())
            {
                outError = std::format("layer '{}': 'entryState' must be a state name string (got invalid/index value)", layer.name);
                return false;
            }
            if (lj.contains("entryStateIndex"))
            {
                const i32 idx = lj["entryStateIndex"].asInt(-1);
                const usize sc = lj["states"].isArray() ? lj["states"].asArray().size() : 0;
                if (!lj["entryStateIndex"].isNumber() || idx < 0 || static_cast<usize>(idx) >= sc)
                {
                    outError = std::format("layer '{}': entryStateIndex {} out of range (states: {})", layer.name, idx, sc);
                    return false;
                }
            }
            layer.entryState        = lj["entryState"].asString();
            if (!std::isfinite(layer.weight) || !std::isfinite(layer.referenceTime))
            {
                outError = std::format("layer '{}' has non-finite weight or referenceTime", layer.name);
                return false;
            }
            copyUnknown(lj.asObject(), layer.extra,
                        { "name", "mask", "weight", "additive", "referenceClip", "referenceTime", "referenceFromRest", "entryState", "states", "transitions" });

            if (!lj["states"].isArray())
            {
                outError = std::format("layer '{}' is missing 'states' array", layer.name);
                return false;
            }
            for (const JsonValue& sj : lj["states"].asArray())
            {
                if (!sj.isObject()) { outError = std::format("layer '{}': state entry must be an object", layer.name); return false; }
                AnimGraphStateDef st{};
                st.id           = sj["id"].asUint(0u);
                st.name         = sj["name"].asString();
                const std::string kStr = jsonStr(sj["kind"], "Clip");
                if (!parseStateKind(kStr, st.kind))
                {
                    outError = std::format("layer '{}', state '{}': unknown kind '{}'", layer.name, st.name, kStr);
                    return false;
                }
                st.clipPath     = sj["clip"].asString();
                st.subGraphPath = sj["subGraph"].asString();
                st.speed        = sj["speed"].asFloat(1.0f);
                st.looping      = sj["looping"].asBool(true);
                st.syncGroup    = sj["syncGroup"].asString();
                st.isEntry      = sj["isEntry"].asBool(false);
                if (sj["pos"].isArray() && sj["pos"].size() >= 2)
                    st.pos = { sj["pos"][0].asFloat(), sj["pos"][1].asFloat() };
                st.paramX = sj["paramX"].asString();
                st.paramY = sj["paramY"].asString();
                if (!std::isfinite(st.speed) || !std::isfinite(st.pos.x) || !std::isfinite(st.pos.y))
                {
                    outError = std::format("layer '{}', state '{}': non-finite speed or pos", layer.name, st.name);
                    return false;
                }
                if (sj["samples1D"].isArray())
                {
                    for (const JsonValue& smj : sj["samples1D"].asArray())
                    {
                        if (!smj.isObject()) { outError = std::format("layer '{}', state '{}': 1D sample must be an object", layer.name, st.name); return false; }
                        AnimBlendSample1DDef s1{};
                        s1.coord    = smj["coord"].asFloat(0.0f);
                        s1.clipPath = smj["clip"].asString();
                        if (!std::isfinite(s1.coord))
                        {
                            outError = std::format("layer '{}', state '{}': non-finite 1D sample coord", layer.name, st.name);
                            return false;
                        }
                        copyUnknown(smj.asObject(), s1.extra, { "coord", "clip" });
                        st.samples1D.push_back(std::move(s1));
                    }
                }
                if (sj["samples2D"].isArray())
                {
                    for (const JsonValue& smj : sj["samples2D"].asArray())
                    {
                        if (!smj.isObject()) { outError = std::format("layer '{}', state '{}': 2D sample must be an object", layer.name, st.name); return false; }
                        AnimBlendSample2DDef s2{};
                        if (smj["coord"].isArray() && smj["coord"].size() >= 2)
                            s2.coord = { smj["coord"][0].asFloat(), smj["coord"][1].asFloat() };
                        s2.clipPath = smj["clip"].asString();
                        if (!std::isfinite(s2.coord.x) || !std::isfinite(s2.coord.y))
                        {
                            outError = std::format("layer '{}', state '{}': non-finite 2D sample coord", layer.name, st.name);
                            return false;
                        }
                        copyUnknown(smj.asObject(), s2.extra, { "coord", "clip" });
                        st.samples2D.push_back(std::move(s2));
                    }
                }
                if (sj["clips"].isArray())
                    for (const JsonValue& c : sj["clips"].asArray()) st.matchClips.push_back(c.asString());
                if (const JsonValue& mj = sj["match"]; mj.isObject())
                {
                    MatchSettings& m = st.match;
                    const auto number = [&](const char* name, f32& v, f32 low, f32 high) { if (const f32 n = mj[name].asFloat(v); std::isfinite(n)) v = std::clamp(n, low, high); };
                    m.moves = mj["moves"].asBool(m.moves);
                    m.hold = mj["hold"].asBool(m.hold);
                    number("path", m.path, 0.0f, 20.0f);
                    number("body", m.body, 0.0f, 20.0f);
                    number("reach", m.reach, 0.02f, 3.0f);
                    number("every", m.every, 0.02f, 2.0f);
                    number("blend", m.blend, 0.0f, 2.0f);
                    number("steer", m.steer, 0.0f, 1440.0f);
                    if (mj["feet"].isArray()) for (const JsonValue& f : mj["feet"].asArray()) m.feet.push_back(f.asString());
                }
                if (sj["events"].isArray())
                {
                    for (const JsonValue& ej : sj["events"].asArray())
                    {
                        if (!ej.isObject()) { outError = std::format("layer '{}', state '{}': event entry must be an object", layer.name, st.name); return false; }
                        AnimGraphEventDef ev{};
                        ev.time       = ej["time"].asFloat(0.0f);
                        ev.name       = ej["name"].asString();
                        ev.value      = ej["value"].asFloat(1.0f);
                        ev.normalized = ej["normalized"].asBool(false);
                        copyUnknown(ej.asObject(), ev.extra, { "time", "name", "value", "normalized" });
                        st.events.push_back(std::move(ev));
                    }
                }
                copyUnknown(sj.asObject(), st.extra,
                            { "id", "name", "kind", "clip", "subGraph", "speed", "looping", "syncGroup", "pos", "isEntry", "paramX", "paramY", "samples1D", "samples2D", "clips", "match", "events" });
                maxSeenId = (std::max)(maxSeenId, st.id);
                layer.states.push_back(std::move(st));
            }

            if (lj["transitions"].isArray())
            {
                for (const JsonValue& tj : lj["transitions"].asArray())
                {
                    if (!tj.isObject()) { outError = std::format("layer '{}': transition entry must be an object", layer.name); return false; }
                    if (tj.contains("from") && !tj["from"].isString())
                    {
                        outError = std::format("layer '{}': transition 'from' must be a state name string (got invalid/index value)", layer.name);
                        return false;
                    }
                    if (tj.contains("to") && !tj["to"].isString())
                    {
                        outError = std::format("layer '{}': transition 'to' must be a state name string (got invalid/index value)", layer.name);
                        return false;
                    }
                    if (tj.contains("fromIndex"))
                    {
                        const i32 idx = tj["fromIndex"].asInt(-1);
                        if (!tj["fromIndex"].isNumber() || idx < 0 || static_cast<usize>(idx) >= layer.states.size())
                        {
                            outError = std::format("layer '{}': transition fromIndex {} out of range", layer.name, idx);
                            return false;
                        }
                    }
                    if (tj.contains("toIndex"))
                    {
                        const i32 idx = tj["toIndex"].asInt(-1);
                        if (!tj["toIndex"].isNumber() || idx < 0 || static_cast<usize>(idx) >= layer.states.size())
                        {
                            outError = std::format("layer '{}': transition toIndex {} out of range", layer.name, idx);
                            return false;
                        }
                    }
                    AnimGraphTransitionDef tr{};
                    tr.id         = tj["id"].asUint(0u);
                    tr.fromState  = tj["from"].asString();
                    tr.toState    = tj["to"].asString();
                    tr.condition  = tj["condition"].asString();
                    tr.duration   = tj["duration"].asFloat(0.20f);
                    const std::string cStr = jsonStr(tj["curve"], "SmoothStep");
                    if (!parseCurve(cStr, tr.curve))
                    {
                        outError = std::format("layer '{}', transition '{}' -> '{}': unknown curve '{}'", layer.name, tr.fromState, tr.toState, cStr);
                        return false;
                    }
                    tr.hasExitTime         = tj["hasExitTime"].asBool(false);
                    tr.exitTime            = tj["exitTime"].asFloat(0.85f);
                    tr.canInterrupt        = tj["canInterrupt"].asBool(true);
                    const std::string iStr = jsonStr(tj["interruptMode"], "Both");
                    if (!parseInterrupt(iStr, tr.interruptMode))
                    {
                        outError = std::format("layer '{}', transition '{}' -> '{}': unknown interruptMode '{}'", layer.name, tr.fromState, tr.toState, iStr);
                        return false;
                    }
                    tr.priority            = tj["priority"].asInt(0);
                    tr.canTransitionToSelf = tj["canTransitionToSelf"].asBool(false);
                    if (!std::isfinite(tr.duration) || tr.duration < 0.0f || !std::isfinite(tr.exitTime))
                    {
                        outError = std::format("layer '{}', transition '{}' -> '{}': invalid duration or exitTime", layer.name, tr.fromState, tr.toState);
                        return false;
                    }
                    copyUnknown(tj.asObject(), tr.extra,
                                { "id", "from", "to", "condition", "duration", "curve", "hasExitTime", "exitTime", "canInterrupt", "interruptMode", "priority", "canTransitionToSelf" });
                    maxSeenId = (std::max)(maxSeenId, tr.id);
                    layer.transitions.push_back(std::move(tr));
                }
            }
            outDoc.layers.push_back(std::move(layer));
        }

        // Assign stable IDs to any states/transitions that omitted "id"
        u32 next = (std::max)(outDoc.nextId, maxSeenId + 1u);
        for (auto& l : outDoc.layers)
        {
            for (auto& s : l.states) if (s.id == 0) s.id = next++;
            for (auto& t : l.transitions) if (t.id == 0) t.id = next++;
        }
        outDoc.nextId = next;
        return true;
    }

    std::string writeAnimGraph(const AnimGraphDoc& doc, bool pretty)
    {
        JsonValue::Object root;
        root["format"]  = kAnimGraphFormat;
        root["version"] = doc.version;
        root["name"]    = doc.name;
        root["nextId"]  = doc.nextId;

        JsonValue::Array params;
        for (const auto& p : doc.parameters)
        {
            JsonValue::Object po;
            po["name"] = p.name;
            po["type"] = paramTypeName(p.type);
            if (p.type == AnimGraphParamType::Bool || p.type == AnimGraphParamType::Trigger)
                po["default"] = (p.defaultValue != 0.0f);
            else if (p.type == AnimGraphParamType::Int)
                po["default"] = static_cast<i32>(std::lround(p.defaultValue));
            else
                po["default"] = p.defaultValue;
            if (p.type == AnimGraphParamType::Float || p.type == AnimGraphParamType::Int)
            {
                po["min"] = p.min;
                po["max"] = p.max;
            }
            mergeUnknown(po, p.extra);
            params.emplace_back(std::move(po));
        }
        root["parameters"] = JsonValue(std::move(params));

        JsonValue::Array layers;
        for (const auto& l : doc.layers)
        {
            JsonValue::Object lo;
            lo["name"]              = l.name;
            if (!l.mask.empty()) lo["mask"] = l.mask;
            lo["weight"]            = l.weight;
            if (l.additive)
            {
                lo["additive"]          = true;
                if (!l.referenceClip.empty()) lo["referenceClip"] = l.referenceClip;
                if (l.referenceTime != 0.0f)  lo["referenceTime"] = l.referenceTime;
                lo["referenceFromRest"] = l.referenceFromRest;
            }
            lo["entryState"] = l.entryState;

            JsonValue::Array states;
            for (const auto& s : l.states)
            {
                JsonValue::Object so;
                so["id"]      = s.id;
                so["name"]    = s.name;
                so["kind"]    = stateKindName(s.kind);
                if (!s.clipPath.empty())     so["clip"]      = s.clipPath;
                if (!s.subGraphPath.empty()) so["subGraph"]  = s.subGraphPath;
                if (s.speed != 1.0f)         so["speed"]     = s.speed;
                if (!s.looping)              so["looping"]   = false;
                if (!s.syncGroup.empty())    so["syncGroup"] = s.syncGroup;
                if (s.isEntry)               so["isEntry"]   = true;
                so["pos"] = JsonValue(JsonValue::Array{ JsonValue(s.pos.x), JsonValue(s.pos.y) });
                if (!s.paramX.empty()) so["paramX"] = s.paramX;
                if (!s.paramY.empty()) so["paramY"] = s.paramY;
                if (!s.samples1D.empty())
                {
                    JsonValue::Array arr;
                    for (const auto& sm : s.samples1D)
                    {
                        JsonValue::Object o;
                        o["coord"] = sm.coord;
                        o["clip"]  = sm.clipPath;
                        mergeUnknown(o, sm.extra);
                        arr.emplace_back(std::move(o));
                    }
                    so["samples1D"] = JsonValue(std::move(arr));
                }
                if (!s.samples2D.empty())
                {
                    JsonValue::Array arr;
                    for (const auto& sm : s.samples2D)
                    {
                        JsonValue::Object o;
                        o["coord"] = JsonValue(JsonValue::Array{ JsonValue(sm.coord.x), JsonValue(sm.coord.y) });
                        o["clip"]  = sm.clipPath;
                        mergeUnknown(o, sm.extra);
                        arr.emplace_back(std::move(o));
                    }
                    so["samples2D"] = JsonValue(std::move(arr));
                }
                if (!s.matchClips.empty())
                {
                    JsonValue::Array arr;
                    for (const std::string& c : s.matchClips) arr.emplace_back(c);
                    so["clips"] = JsonValue(std::move(arr));
                }
                if (s.kind == AnimStateKind::Match)
                {
                    const MatchSettings& m = s.match;
                    JsonValue::Object o;
                    o["moves"] = m.moves; o["hold"] = m.hold; o["path"] = m.path; o["body"] = m.body; o["reach"] = m.reach; o["every"] = m.every; o["blend"] = m.blend; o["steer"] = m.steer;
                    if (!m.feet.empty())
                    {
                        JsonValue::Array arr;
                        for (const std::string& f : m.feet) arr.emplace_back(f);
                        o["feet"] = JsonValue(std::move(arr));
                    }
                    so["match"] = JsonValue(std::move(o));
                }
                if (!s.events.empty())
                {
                    JsonValue::Array arr;
                    for (const auto& ev : s.events)
                    {
                        JsonValue::Object o;
                        o["time"]  = ev.time;
                        o["name"]  = ev.name;
                        o["value"] = ev.value;
                        if (ev.normalized) o["normalized"] = true;
                        mergeUnknown(o, ev.extra);
                        arr.emplace_back(std::move(o));
                    }
                    so["events"] = JsonValue(std::move(arr));
                }
                mergeUnknown(so, s.extra);
                states.emplace_back(std::move(so));
            }
            lo["states"] = JsonValue(std::move(states));

            JsonValue::Array trans;
            for (const auto& t : l.transitions)
            {
                JsonValue::Object to;
                to["id"]        = t.id;
                to["from"]      = t.fromState;
                to["to"]        = t.toState;
                to["condition"] = t.condition;
                to["duration"]  = t.duration;
                to["curve"]     = transitionCurveName(t.curve);
                if (t.hasExitTime)
                {
                    to["hasExitTime"] = true;
                    to["exitTime"]    = t.exitTime;
                }
                if (!t.canInterrupt) to["canInterrupt"] = false;
                if (t.interruptMode != AnimInterruptMode::Both) to["interruptMode"] = interruptModeName(t.interruptMode);
                if (t.priority != 0) to["priority"] = t.priority;
                if (t.canTransitionToSelf) to["canTransitionToSelf"] = true;
                mergeUnknown(to, t.extra);
                trans.emplace_back(std::move(to));
            }
            lo["transitions"] = JsonValue(std::move(trans));
            mergeUnknown(lo, l.extra);
            layers.emplace_back(std::move(lo));
        }
        root["layers"] = JsonValue(std::move(layers));
        mergeUnknown(root, doc.extra);
        return json::write(JsonValue(std::move(root)), pretty);
    }

    // =================================================================================
    // CompiledAnimGraph Lookups & Compiler / Validator
    // =================================================================================
    u32 CompiledAnimGraph::findParam(std::string_view paramName) const noexcept
    {
        for (usize i = 0; i < params.size(); ++i)
            if (params[i].name == paramName) return static_cast<u32>(i);
        return kInvalidIndex;
    }

    u32 CompiledAnimGraph::findLayer(std::string_view layerName) const noexcept
    {
        for (usize i = 0; i < layers.size(); ++i)
            if (layers[i].name == layerName) return static_cast<u32>(i);
        return kInvalidIndex;
    }

    u32 CompiledAnimGraph::findState(u32 layerIdx, std::string_view stateName) const noexcept
    {
        if (layerIdx >= layers.size()) return kInvalidIndex;
        const CompiledLayer& l = layers[layerIdx];
        for (u32 i = 0; i < l.stateCount; ++i)
            if (states[l.stateFirst + i].name == stateName) return i;
        return kInvalidIndex;
    }

    std::shared_ptr<const CompiledAnimGraph> compileAnimGraph(
        const AnimGraphDoc& doc, AssetDatabase& assets, std::string& outError, bool validateClips)
    {
        outError.clear();
        if (doc.version == 0 || doc.version > kAnimGraphVersion)
        {
            outError = std::format("unsupported animation graph version {}", doc.version);
            return nullptr;
        }
        if (doc.layers.empty())
        {
            outError = "animation graph must have at least one layer";
            return nullptr;
        }

        auto g = std::make_shared<CompiledAnimGraph>();
        g->version = doc.version;
        g->name    = doc.name;

        // 1. Parameters
        for (const auto& p : doc.parameters)
        {
            if (p.name.empty()) { outError = "parameter has an empty name"; return nullptr; }
            if (g->paramIndex.contains(p.name))
            {
                outError = std::format("duplicate parameter '{}'", p.name);
                return nullptr;
            }
            const u32 idx = static_cast<u32>(g->params.size());
            g->paramIndex[p.name] = idx;
            g->params.push_back({ p.name, p.type, p.defaultValue, p.min, p.max });
        }

        auto internSyncGroup = [&](const std::string& name) -> u32 {
            if (name.empty()) return kInvalidIndex;
            for (usize i = 0; i < g->syncGroupNames.size(); ++i)
                if (g->syncGroupNames[i] == name) return static_cast<u32>(i);
            if (g->syncGroupNames.size() >= kMaxSyncGroupsPerLayer) return kInvalidIndex;
            g->syncGroupNames.push_back(name);
            return static_cast<u32>(g->syncGroupNames.size() - 1);
        };

        auto resolveClip = [&](const std::string& path, const std::string& where) -> u64 {
            if (path.empty())
            {
                if (validateClips) outError = std::format("{}: missing clip path", where);
                return 0;
            }
            const u64 id = assets.resolve(path, reflect::AssetKind::AnimClip);
            if ((!id || !assets.animClip(id)) && validateClips)
            {
                outError = std::format("{}: missing clip '{}'", where, path);
                return 0;
            }
            return id;
        };

        // 2. Layers, States, Samples, Events, Transitions
        std::unordered_set<std::string> layerNames;
        for (usize li = 0; li < doc.layers.size(); ++li)
        {
            const AnimGraphLayerDef& ld = doc.layers[li];
            if (ld.name.empty()) { outError = std::format("layer {} has an empty name", li); return nullptr; }
            if (!layerNames.insert(ld.name).second)
            {
                outError = std::format("duplicate layer name '{}'", ld.name);
                return nullptr;
            }
            if (ld.states.size() > 4096)
            {
                outError = std::format("layer '{}' has {} states, more than 4096", ld.name, ld.states.size());
                return nullptr;
            }
            if (ld.states.empty())
            {
                outError = std::format("layer '{}' has no states", ld.name);
                return nullptr;
            }

            CompiledLayer cl{};
            cl.name              = ld.name;
            cl.maskName          = ld.mask;
            cl.weight            = std::clamp(ld.weight, 0.0f, 1.0f);
            cl.additive          = ld.additive;
            cl.referenceTime     = ld.referenceTime;
            cl.referenceFromRest = ld.referenceFromRest;
            if (!ld.referenceClip.empty())
            {
                cl.referenceClipId = assets.resolve(ld.referenceClip, reflect::AssetKind::AnimClip);
                if ((!cl.referenceClipId || !assets.animClip(cl.referenceClipId)) && validateClips)
                {
                    outError = std::format("layer '{}': missing additive reference clip '{}'", ld.name, ld.referenceClip);
                    return nullptr;
                }
            }
            cl.stateFirst = static_cast<u32>(g->states.size());
            cl.stateCount = static_cast<u32>(ld.states.size());

            // Validate entry states (detect duplicate entry states!)
            std::vector<u32> flaggedEntries;
            std::unordered_map<std::string, u32> localStateMap;
            for (usize si = 0; si < ld.states.size(); ++si)
            {
                const AnimGraphStateDef& sd = ld.states[si];
                if (sd.name.empty())
                {
                    outError = std::format("layer '{}': state {} has an empty name", ld.name, si);
                    return nullptr;
                }
                if (localStateMap.contains(sd.name))
                {
                    outError = std::format("layer '{}': duplicate state name '{}'", ld.name, sd.name);
                    return nullptr;
                }
                localStateMap[sd.name] = static_cast<u32>(si);
                if (sd.isEntry) flaggedEntries.push_back(static_cast<u32>(si));
            }
            if (flaggedEntries.size() > 1)
            {
                outError = std::format("layer '{}': multiple entry states ('{}' and '{}')",
                    ld.name, ld.states[flaggedEntries[0]].name, ld.states[flaggedEntries[1]].name);
                return nullptr;
            }
            if (!ld.entryState.empty())
            {
                const auto it = localStateMap.find(ld.entryState);
                if (it == localStateMap.end())
                {
                    outError = std::format("layer '{}': entry state '{}' does not exist", ld.name, ld.entryState);
                    return nullptr;
                }
                if (!flaggedEntries.empty() && flaggedEntries[0] != it->second)
                {
                    outError = std::format("layer '{}': two entry states ('{}' and '{}')",
                        ld.name, ld.entryState, ld.states[flaggedEntries[0]].name);
                    return nullptr;
                }
                cl.entryState = it->second;
            }
            else if (!flaggedEntries.empty())
            {
                cl.entryState = flaggedEntries[0];
            }
            else
            {
                cl.entryState = 0;
            }

            // Compile states
            for (usize si = 0; si < ld.states.size(); ++si)
            {
                const AnimGraphStateDef& sd = ld.states[si];
                const std::string where = std::format("layer '{}', state '{}'", ld.name, sd.name);
                CompiledState cs{};
                cs.authorId  = sd.id;
                cs.name      = sd.name;
                cs.kind      = sd.kind;
                cs.speed     = sd.speed;
                cs.looping   = sd.looping;
                cs.syncGroup = internSyncGroup(sd.syncGroup);
                if (cs.syncGroup == kInvalidIndex && !sd.syncGroup.empty())
                {
                    outError = std::format("{}: more than {} sync groups", where, kMaxSyncGroupsPerLayer);
                    return nullptr;
                }
                if ((std::max)(sd.samples1D.size(), sd.samples2D.size()) > kMaxBlendSamples)
                {
                    outError = std::format("{}: more than {} clips in a blend", where, kMaxBlendSamples);
                    return nullptr;
                }
                cl.subGraphs |= sd.kind == AnimStateKind::SubGraph;
                cl.matches   |= sd.kind == AnimStateKind::Match;
                g->matches   |= cl.matches;

                if (sd.kind == AnimStateKind::Clip)
                {
                    cs.clipId = resolveClip(sd.clipPath, where);
                    if (!outError.empty()) return nullptr;
                }
                else if (sd.kind == AnimStateKind::Blend1D)
                {
                    cs.paramX = g->findParam(sd.paramX);
                    if (cs.paramX == kInvalidIndex)
                    {
                        outError = std::format("{}: Blend1D parameter '{}' does not exist", where, sd.paramX);
                        return nullptr;
                    }
                    if (sd.samples1D.empty())
                    {
                        outError = std::format("{}: Blend1D has no samples", where);
                        return nullptr;
                    }
                    cs.sampleFirst = static_cast<u32>(g->samples1D.size());
                    std::vector<CompiledSample1D> sorted;
                    sorted.reserve(sd.samples1D.size());
                    for (const auto& sm : sd.samples1D)
                    {
                        const u64 cid = resolveClip(sm.clipPath, where);
                        if (!outError.empty()) return nullptr;
                        sorted.push_back({ sm.coord, cid });
                    }
                    std::sort(sorted.begin(), sorted.end(), [](const CompiledSample1D& a, const CompiledSample1D& b) { return a.coord < b.coord; });
                    for (const auto& s1 : sorted) g->samples1D.push_back(s1);
                    cs.sampleCount = static_cast<u32>(sorted.size());
                }
                else if (sd.kind == AnimStateKind::Blend2D)
                {
                    cs.paramX = g->findParam(sd.paramX);
                    cs.paramY = g->findParam(sd.paramY);
                    if (cs.paramX == kInvalidIndex || cs.paramY == kInvalidIndex)
                    {
                        outError = std::format("{}: Blend2D parameter '{}' / '{}' does not exist", where, sd.paramX, sd.paramY);
                        return nullptr;
                    }
                    if (sd.samples2D.empty())
                    {
                        outError = std::format("{}: Blend2D has no samples", where);
                        return nullptr;
                    }
                    cs.sampleFirst = static_cast<u32>(g->samples2D.size());
                    for (const auto& sm : sd.samples2D)
                    {
                        const u64 cid = resolveClip(sm.clipPath, where);
                        if (!outError.empty()) return nullptr;
                        g->samples2D.push_back({ sm.coord, cid });
                    }
                    cs.sampleCount = static_cast<u32>(sd.samples2D.size());
                }
                else if (sd.kind == AnimStateKind::Match)
                {
                    if (sd.matchClips.empty())
                    {
                        outError = std::format("{}: Match has no clips", where);
                        return nullptr;
                    }
                    auto def = std::make_shared<MatchDef>();
                    def->settings = sd.match;
                    for (const std::string& path : sd.matchClips)
                    {
                        const u64 cid = resolveClip(path, where);
                        if (!outError.empty()) return nullptr;
                        def->clips.push_back(cid);
                    }
                    cs.match = std::move(def);
                }
                else if (sd.kind == AnimStateKind::SubGraph)
                {
                    if (sd.subGraphPath.empty())
                    {
                        outError = std::format("{}: SubGraph state has empty subGraph path", where);
                        return nullptr;
                    }
                    cs.subGraphId = assets.resolve(sd.subGraphPath, reflect::AssetKind::AnimGraph);
                    if (!cs.subGraphId && validateClips)
                    {
                        outError = std::format("{}: missing subGraph '{}'", where, sd.subGraphPath);
                        return nullptr;
                    }
                }

                cs.eventFirst = static_cast<u32>(g->events.size());
                for (const auto& ev : sd.events)
                    if (!std::isfinite(ev.time) || !std::isfinite(ev.value))
                    {
                        outError = std::format("{}: event '{}' has no proper time or value", where, ev.name);
                        return nullptr;
                    }
                for (const auto& ev : sd.events)
                    g->events.push_back({ ev.time, ev.name, ev.value, ev.normalized });
                cs.eventCount = static_cast<u32>(sd.events.size());

                g->states.push_back(std::move(cs));
            }

            // Compile transitions grouped by source state + Any State
            std::vector<std::vector<CompiledTransition>> perState(ld.states.size());
            std::vector<CompiledTransition> anyStateTrans;
            // Adjacency list for zero-length transition cycle detection
            std::vector<std::vector<u32>> zeroLenAdj(ld.states.size());

            for (usize ti = 0; ti < ld.transitions.size(); ++ti)
            {
                const AnimGraphTransitionDef& td = ld.transitions[ti];
                const bool isAny = td.fromState.empty() || td.fromState == "*";
                const std::string fromLabel = isAny ? "Any State" : td.fromState;
                const std::string where = std::format("layer '{}', state '{}', transition -> '{}'", ld.name, fromLabel, td.toState);

                u32 fromIdx = kInvalidIndex;
                if (!isAny)
                {
                    const auto it = localStateMap.find(td.fromState);
                    if (it == localStateMap.end())
                    {
                        outError = std::format("{}: source state '{}' does not exist", where, td.fromState);
                        return nullptr;
                    }
                    fromIdx = it->second;
                }
                const auto toIt = localStateMap.find(td.toState);
                if (toIt == localStateMap.end())
                {
                    outError = std::format("{}: target state '{}' does not exist", where, td.toState);
                    return nullptr;
                }
                const u32 toIdx = toIt->second;

                if (!std::isfinite(td.duration) || td.duration < 0.0f)
                {
                    outError = std::format("{}: invalid transition duration {}", where, td.duration);
                    return nullptr;
                }
                if (td.hasExitTime && (!std::isfinite(td.exitTime) || td.exitTime < 0.0f || td.exitTime > 1.0f))
                {
                    outError = std::format("{}: exitTime {} must be in [0, 1]", where, td.exitTime);
                    return nullptr;
                }

                CompiledTransition ct{};
                ct.authorId            = td.id;
                ct.fromState           = fromIdx;
                ct.toState             = toIdx;
                ct.duration            = td.duration;
                ct.curve               = td.curve;
                ct.hasExitTime         = td.hasExitTime;
                ct.exitTime            = td.exitTime;
                ct.canInterrupt        = td.canInterrupt;
                ct.interruptMode       = td.interruptMode;
                ct.priority            = td.priority;
                ct.canTransitionToSelf = td.canTransitionToSelf;
                ct.conditionText       = td.condition;
                ct.condFirst           = static_cast<u32>(g->condOps.size());
                ct.triggerFirst        = static_cast<u32>(g->triggerParamIndices.size());

                // Parse & compile condition
                const std::string trimmed = [&] {
                    std::string s = td.condition;
                    while (!s.empty() && std::isspace(static_cast<u8>(s.front()))) s.erase(s.begin());
                    while (!s.empty() && std::isspace(static_cast<u8>(s.back()))) s.pop_back();
                    return s;
                }();
                if (!trimmed.empty())
                {
                    std::vector<CondTok> toks;
                    std::string cErr;
                    if (!lexCondition(trimmed, toks, cErr))
                    {
                        outError = std::format("{}: {}", where, cErr);
                        return nullptr;
                    }
                    std::vector<u32> triggers;
                    CondParser parser(toks, *g, g->propRefs, g->factRefs, g->condOps, triggers);
                    if (!parser.parse(cErr))
                    {
                        outError = std::format("{}: {}", where, cErr);
                        return nullptr;
                    }
                    if (stackOf(g->condOps, ct.condFirst) > kCondStack)
                    {
                        outError = std::format("{}: condition is nested too deeply", where);
                        return nullptr;
                    }
                    for (u32 idx : triggers) g->triggerParamIndices.push_back(idx);
                    ct.triggerCount = static_cast<u32>(triggers.size());
                }
                ct.condCount = static_cast<u32>(g->condOps.size()) - ct.condFirst;

                // Record zero-length edge for cycle detection
                if (td.duration <= 1e-4f && !td.hasExitTime)
                {
                    if (isAny)
                    {
                        // With a condition two of them are the usual "hit" and "dead", not a circle (and a frame takes four steps at most).
                        if (trimmed.empty()) for (u32 s = 0; s < ld.states.size(); ++s)
                            if (s != toIdx || td.canTransitionToSelf) zeroLenAdj[s].push_back(toIdx);
                    }
                    else if (fromIdx != toIdx || td.canTransitionToSelf)
                    {
                        zeroLenAdj[fromIdx].push_back(toIdx);
                    }
                }

                cl.history |= td.curve == AnimTransitionCurve::Inertial || (toIdx == fromIdx || (isAny && td.canTransitionToSelf));
                if (isAny) anyStateTrans.push_back(std::move(ct));
                else perState[fromIdx].push_back(std::move(ct));
            }

            // Detect cycles of zero-length transitions via 3-color DFS
            {
                std::vector<u8> color(ld.states.size(), 0);  // 0 = unvisited, 1 = on stack, 2 = done
                auto dfs = [&](auto&& self, u32 u) -> bool {
                    color[u] = 1;
                    for (u32 v : zeroLenAdj[u])
                    {
                        if (color[v] == 1)
                        {
                            outError = std::format("layer '{}': cycle of zero-length transitions involving '{}' -> '{}'",
                                ld.name, ld.states[u].name, ld.states[v].name);
                            return false;
                        }
                        if (color[v] == 0 && !self(self, v)) return false;
                    }
                    color[u] = 2;
                    return true;
                };
                for (u32 s = 0; s < ld.states.size(); ++s)
                    if (color[s] == 0 && !dfs(dfs, s)) return nullptr;
            }

            // Sort transitions by descending priority and pack flat
            auto byPriority = [](const CompiledTransition& a, const CompiledTransition& b) { return a.priority > b.priority; };
            std::stable_sort(anyStateTrans.begin(), anyStateTrans.end(), byPriority);
            cl.anyTransFirst = static_cast<u32>(g->transitions.size());
            cl.anyTransCount = static_cast<u32>(anyStateTrans.size());
            for (auto& t : anyStateTrans) g->transitions.push_back(std::move(t));

            for (u32 si = 0; si < cl.stateCount; ++si)
            {
                std::stable_sort(perState[si].begin(), perState[si].end(), byPriority);
                CompiledState& cs = g->states[cl.stateFirst + si];
                cs.transFirst = static_cast<u32>(g->transitions.size());
                cs.transCount = static_cast<u32>(perState[si].size());
                for (auto& t : perState[si]) g->transitions.push_back(std::move(t));
            }

            g->layers.push_back(std::move(cl));
        }

        return g;
    }

    // =================================================================================
    // Per-Character Runtime Player (zero alloc in steady state, hot-reload safe)
    // =================================================================================
    void AnimGraphPlayer::bind(u64 assetId, u32 revision, std::shared_ptr<const CompiledAnimGraph> compiled)
    {
        if (!compiled)
        {
            graph.reset();
            graphId = assetId;
            graphRevision = revision;
            return;
        }

        // Capture previous parameter values (only non-default runtime overrides) and per-layer state by name for seamless hot-reload!
        std::vector<std::pair<std::string, f32>> savedParams;
        struct SavedLayer { std::string layerName, stateName; f32 stateTime, normalizedTime; std::array<f32, kMaxSyncGroupsPerLayer> sync; };
        std::vector<SavedLayer> savedLayers;
        if (graph && graphId == assetId)
        {
            savedParams.reserve(graph->params.size());
            for (usize i = 0; i < graph->params.size() && i < params.size(); ++i)
                if (std::abs(params[i] - graph->params[i].defaultValue) > 1e-5f)
                    savedParams.emplace_back(graph->params[i].name, params[i]);

            savedLayers.reserve(graph->layers.size());
            for (usize li = 0; li < graph->layers.size() && li < layers.size(); ++li)
            {
                const CompiledLayer& ol = graph->layers[li];
                const u32 st = layers[li].currentState;
                if (st < ol.stateCount)
                    savedLayers.push_back({ ol.name, graph->states[ol.stateFirst + st].name, layers[li].stateTime, layers[li].normalizedTime, layers[li].syncPhases });
            }
        }

        graph         = std::move(compiled);
        graphId       = assetId;
        graphRevision = revision;

        params.resize(graph->params.size());
        for (usize i = 0; i < graph->params.size(); ++i) params[i] = graph->params[i].defaultValue;
        for (const auto& [name, val] : savedParams)
        {
            const u32 idx = graph->findParam(name);
            if (idx != kInvalidIndex) params[idx] = val;
        }

        propValues.assign(graph->propRefs.size(), CondVal{});
        factValues.assign(graph->factRefs.size(), CondVal{});

        layers.resize(graph->layers.size());
        for (usize li = 0; li < graph->layers.size(); ++li)
        {
            const CompiledLayer& cl = graph->layers[li];
            AnimGraphLayerRuntime& lr = layers[li];
            lr.currentState        = cl.entryState;
            lr.prevState           = cl.entryState;
            lr.stateTime           = 0.0f;
            lr.prevStateTime       = 0.0f;
            lr.normalizedTime      = 0.0f;
            lr.transitionElapsed   = 0.0f;
            lr.transitionDuration  = 0.0f;
            lr.inTransition        = false;
            lr.activeTransitionIdx = kInvalidIndex;
            lr.inertialState.reset();
            lr.hasLastOutput       = false;
            lr.duration            = 0.0f;
            lr.fromPicture         = false;
            lr.subs.clear();
            lr.matches.clear();
            lr.cachedMaskVersion   = 0;
            lr.cachedMaskSkel      = 0;

            for (const auto& sl : savedLayers)
            {
                if (sl.layerName != cl.name) continue;
                const u32 mapped = graph->findState(static_cast<u32>(li), sl.stateName);
                if (mapped != kInvalidIndex)
                {
                    lr.currentState   = mapped;
                    lr.prevState      = mapped;
                    lr.stateTime      = sl.stateTime;
                    lr.normalizedTime = sl.normalizedTime;
                    lr.syncPhases     = sl.sync;
                }
                break;
            }
            lr.shown = graph->states[cl.stateFirst + lr.currentState].kind == AnimStateKind::Empty ? 0.0f : 1.0f;
        }
    }

    void AnimGraphPlayer::resetToDefaults()
    {
        if (!graph) return;
        for (usize i = 0; i < graph->params.size() && i < params.size(); ++i)
            params[i] = graph->params[i].defaultValue;
        for (usize li = 0; li < graph->layers.size() && li < layers.size(); ++li)
        {
            AnimGraphLayerRuntime& lr = layers[li];
            lr.currentState        = graph->layers[li].entryState;
            lr.prevState           = lr.currentState;
            lr.stateTime           = 0.0f;
            lr.prevStateTime       = 0.0f;
            lr.normalizedTime      = 0.0f;
            lr.inTransition        = false;
            lr.activeTransitionIdx = kInvalidIndex;
            lr.inertialState.reset();
            lr.hasLastOutput       = false;
            lr.syncPhases.fill(0.0f);
            lr.duration            = 0.0f;
            lr.fromPicture         = false;
            const CompiledLayer& cl = graph->layers[li];
            lr.shown = cl.stateCount && graph->states[cl.stateFirst + cl.entryState].kind == AnimStateKind::Empty ? 0.0f : 1.0f;
            for (auto& sub : lr.subs) if (sub) sub->resetToDefaults();
            for (auto& m : lr.matches) if (m) m->restart();
        }
    }

    void AnimGraphPlayer::prepare(const AssetDatabase& assets, u32 depth)
    {
        if (!graph || depth >= kMaxSubGraphDepth) return;
        for (usize li = 0; li < graph->layers.size() && li < layers.size(); ++li)
        {
            const CompiledLayer& cl = graph->layers[li];
            if (cl.matches && layers[li].matches.size() != cl.stateCount)
            {
                layers[li].matches.clear();
                for (u32 s = 0; s < cl.stateCount; ++s) layers[li].matches.push_back(graph->states[cl.stateFirst + s].match ? std::make_unique<MatchRun>() : nullptr);
            }
            if (!cl.subGraphs) continue;
            auto& subs = layers[li].subs;
            subs.resize(cl.stateCount);
            for (u32 s = 0; s < cl.stateCount; ++s)
            {
                const CompiledState& st = graph->states[cl.stateFirst + s];
                const AnimGraphAsset* g = st.kind == AnimStateKind::SubGraph ? assets.animGraph(st.subGraphId) : nullptr;
                if (!g || !g->compiled) { subs[s].reset(); continue; }
                if (!subs[s]) subs[s] = std::make_unique<AnimGraphPlayer>();
                AnimGraphPlayer& sub = *subs[s];
                if (sub.graphId != g->id || sub.graphRevision != g->revision)
                {
                    sub.bind(g->id, g->revision, g->compiled);
                    sub.outer.clear();
                    for (const CompiledParam& p : g->compiled->params) sub.outer.push_back(graph->findParam(p.name));
                }
                sub.prepare(assets, depth + 1);
            }
        }
    }

    bool AnimGraphPlayer::setParamByName(std::string_view name, f32 value) noexcept
    {
        if (!graph) return false;
        const u32 idx = graph->findParam(name);
        if (idx == kInvalidIndex || idx >= params.size()) return false;
        params[idx] = value;
        return true;
    }

    f32 AnimGraphPlayer::getParamByName(std::string_view name, f32 def) const noexcept
    {
        if (!graph) return def;
        const u32 idx = graph->findParam(name);
        return (idx != kInvalidIndex && idx < params.size()) ? params[idx] : def;
    }

    std::string_view AnimGraphPlayer::currentStateName(u32 layerIdx) const noexcept
    {
        if (!graph || layerIdx >= graph->layers.size() || layerIdx >= layers.size()) return {};
        const CompiledLayer& cl = graph->layers[layerIdx];
        const u32 st = layers[layerIdx].currentState;
        return st < cl.stateCount ? std::string_view(graph->states[cl.stateFirst + st].name) : std::string_view{};
    }

    void AnimGraphPlayer::evaluate(f32 dt, const SkeletonAsset& skel, const AssetDatabase& assets,
                                   bool useInertialGlobal, Pose& outPose, RootMotionDelta* outRootMotion,
                                   std::vector<std::pair<std::string, f32>>* outAnimEvents,
                                   std::vector<AnimStateChangeEvent>* outStateEvents,
                                   u32 maskVersion, u32 subDepth)
    {
        if (outRootMotion) outRootMotion->reset();
        if (!graph || graph->layers.empty())
        {
            outPose.setRestPose(skel);
            return;
        }
        if (layers.size() != graph->layers.size())
            bind(graphId, graphRevision, graph);

        const CompiledAnimGraph& g = *graph;
        prepare(assets, subDepth);
        led = false;

        // Points on a plane: a point counts for less the further one goes from it towards any other one (gradient band, R. S. Johansen 2009).
        // It is exact at the points, and nothing jumps in between.
        using Weights = std::array<f32, kMaxBlendSamples>;
        const auto weights2D = [&](const CompiledState& st, Weights& w) {
            const Vec2 p{ getParam(st.paramX, 0.0f), getParam(st.paramY, 0.0f) };
            f32 sum = 0.0f;
            for (u32 i = 0; i < st.sampleCount; ++i)
            {
                const Vec2 a = g.samples2D[st.sampleFirst + i].coord;
                f32 least = 1.0f;
                for (u32 k = 0; k < st.sampleCount; ++k)
                {
                    const Vec2 way = g.samples2D[st.sampleFirst + k].coord - a;
                    const f32 far2 = way.lengthSq();
                    if (k == i || far2 < 1e-10f) continue;
                    least = (std::min)(least, 1.0f - ((p.x - a.x) * way.x + (p.y - a.y) * way.y) / far2);
                }
                w[i] = least > 0.0f ? least : 0.0f;
                sum += w[i];
            }
            if (!(sum > 1e-9f)) { w.fill(0.0f); w[0] = sum = 1.0f; }
            for (u32 i = 0; i < st.sampleCount; ++i) w[i] /= sum;
        };

        auto stateDuration = [&](const CompiledState& st) -> f32 {
            if (st.kind == AnimStateKind::Clip)
            {
                const AnimClipAsset* c = assets.animClip(st.clipId);
                return c ? (std::max)(c->duration, 1e-4f) : 1.0f;
            }
            if (st.kind == AnimStateKind::Blend1D && st.sampleCount > 0)
            {
                const f32 p = getParam(st.paramX, 0.0f);
                const u32 f = st.sampleFirst;
                const u32 n = st.sampleCount;
                if (n == 1 || p <= g.samples1D[f].coord)
                {
                    const AnimClipAsset* c = assets.animClip(g.samples1D[f].clipId);
                    return c ? (std::max)(c->duration, 1e-4f) : 1.0f;
                }
                if (p >= g.samples1D[f + n - 1].coord)
                {
                    const AnimClipAsset* c = assets.animClip(g.samples1D[f + n - 1].clipId);
                    return c ? (std::max)(c->duration, 1e-4f) : 1.0f;
                }
                for (u32 i = 0; i + 1 < n; ++i)
                {
                    const auto& a = g.samples1D[f + i];
                    const auto& b = g.samples1D[f + i + 1];
                    if (p >= a.coord && p <= b.coord)
                    {
                        const f32 span = b.coord - a.coord;
                        const f32 alpha = span > 1e-5f ? (p - a.coord) / span : 0.0f;
                        const AnimClipAsset* ca = assets.animClip(a.clipId);
                        const AnimClipAsset* cb = assets.animClip(b.clipId);
                        const f32 da = ca ? (std::max)(ca->duration, 1e-4f) : 1.0f;
                        const f32 db = cb ? (std::max)(cb->duration, 1e-4f) : 1.0f;
                        return da + (db - da) * alpha;
                    }
                }
            }
            if (st.kind == AnimStateKind::Blend2D && st.sampleCount > 0)
            {
                Weights w;
                weights2D(st, w);
                f32 whole = 0.0f;
                for (u32 i = 0; i < st.sampleCount; ++i)
                {
                    if (w[i] <= 0.0f) continue;
                    const AnimClipAsset* c = assets.animClip(g.samples2D[st.sampleFirst + i].clipId);
                    whole += w[i] * (c ? (std::max)(c->duration, 1e-4f) : 1.0f);
                }
                return whole;
            }
            return 1.0f;
        };

        auto emitClipEvents = [&](const AnimClipAsset& clip, f32 t0, f32 t1, f32 step) {
            if (!outAnimEvents || step <= 0.0f || clip.events.empty()) return;
            const f32 dur = (std::max)(clip.duration, 1e-4f);
            const auto wrapT = [&](f32 t) { return clip.looping ? std::fmod(std::fmod(t, dur) + dur, dur) : std::clamp(t, 0.0f, dur); };
            const f32 a = wrapT(t0), b = wrapT(t1);
            const bool wrapped = clip.looping && (b < a || step >= dur);
            for (const AnimEvent& ev : clip.events)
            {
                const f32 et = std::clamp(ev.time, 0.0f, dur);
                const bool crossed = wrapped ? (et > a || et <= b) : ((et > a || (t0 == 0.0f && et == 0.0f)) && et <= b);
                if (crossed) outAnimEvents->emplace_back(ev.name, ev.value);
            }
        };

        auto emitStateEvents = [&](const CompiledState& st, f32 t0, f32 t1, f32 dur, f32 step) {
            if (!outAnimEvents || step <= 0.0f || st.eventCount == 0) return;
            const auto wrapT = [&](f32 t) { return st.looping ? std::fmod(std::fmod(t, dur) + dur, dur) : std::clamp(t, 0.0f, dur); };
            const f32 a = wrapT(t0), b = wrapT(t1);
            const bool wrapped = st.looping && (b < a || step >= dur);
            for (u32 i = 0; i < st.eventCount; ++i)
            {
                const CompiledEvent& ev = g.events[st.eventFirst + i];
                const f32 et = std::clamp(ev.normalized ? ev.time * dur : ev.time, 0.0f, dur);
                const bool crossed = wrapped ? (et > a || et <= b) : ((et > a || (t0 == 0.0f && et == 0.0f)) && et <= b);
                if (crossed) outAnimEvents->emplace_back(ev.name, ev.value);
            }
        };

        auto evalSingleClip = [&](const AnimClipAsset* c, f32 prevT, f32 currT, f32 step, Pose& dst,
                                  AnimSampleCursor* cur, RootMotionDelta* rm, bool fireEv) {
            if (!c) { dst.setRestPose(skel); return; }
            sampleClipFast(skel, *c, currT, dst, cur);
            if (c->rootMotion)
            {
                if (rm && prevT >= 0.0f) *rm = extractRootMotion(skel, *c, prevT, currT, cur);
                stripRootMotionFromPose(skel, *c, dst, cur);
            }
            if (fireEv) emitClipEvents(*c, prevT, currT, step);
        };

        auto evalState = [&](const CompiledLayer& cl, AnimGraphLayerRuntime& lr, u32 localIdx,
                             f32 tPrev, f32 tCurr, f32 step, Pose& dst,
                             AnimSampleCursor* curA, AnimSampleCursor* curB, RootMotionDelta* rm, bool fireEv) {
            if (rm) rm->reset();
            if (localIdx >= cl.stateCount) { dst.setRestPose(skel); return; }
            const CompiledState& st = g.states[cl.stateFirst + localIdx];
            if (st.kind == AnimStateKind::Empty)
            {
                dst.setRestPose(skel);
                return;
            }
            if (st.kind == AnimStateKind::Clip)
            {
                const AnimClipAsset* c = assets.animClip(st.clipId);
                evalSingleClip(c, tPrev, tCurr, step, dst, curA, rm, fireEv);
                if (fireEv && c) emitStateEvents(st, tPrev, tCurr, (std::max)(c->duration, 1e-4f), step);
                return;
            }
            if (st.kind == AnimStateKind::Blend1D)
            {
                if (st.sampleCount == 0) { dst.setRestPose(skel); return; }
                const f32 p = getParam(st.paramX, 0.0f);
                const f32 dur = stateDuration(st);
                const f32 phCurr = st.looping ? wrap01(tCurr / dur) : std::clamp(tCurr / dur, 0.0f, 1.0f);
                const f32 phPrev = tPrev >= 0.0f ? (st.looping ? wrap01(tPrev / dur) : std::clamp(tPrev / dur, 0.0f, 1.0f)) : -1.0f;

                auto sampleAtPhase = [&](u64 clipId, Pose& pDst, AnimSampleCursor* cur, RootMotionDelta* sRm, bool speaks) {
                    const AnimClipAsset* c = assets.animClip(clipId);
                    if (!c) { pDst.setRestPose(skel); return; }
                    const f32 cdur = (std::max)(c->duration, 1e-4f);
                    const f32 ct = phCurr * cdur;
                    sampleClipFast(skel, *c, ct, pDst, cur);
                    if (fireEv && speaks && phPrev >= 0.0f) emitClipEvents(*c, phPrev * cdur, ct, step);  // steps are heard once, from the clip that counts most
                    if (c->rootMotion)
                    {
                        if (sRm && phPrev >= 0.0f)
                        {
                            const f32 pt = phPrev * cdur;
                            const f32 et = (phCurr < phPrev && c->looping) ? (phCurr + 1.0f) * cdur : ct;
                            *sRm = extractRootMotion(skel, *c, pt, et, cur);
                        }
                        stripRootMotionFromPose(skel, *c, pDst, cur);
                    }
                };

                const u32 f = st.sampleFirst, n = st.sampleCount;
                if (n == 1 || p <= g.samples1D[f].coord)
                {
                    sampleAtPhase(g.samples1D[f].clipId, dst, curA, rm, true);
                }
                else if (p >= g.samples1D[f + n - 1].coord)
                {
                    sampleAtPhase(g.samples1D[f + n - 1].clipId, dst, curA, rm, true);
                }
                else
                {
                    bool blended = false;
                    for (u32 i = 0; i + 1 < n; ++i)
                    {
                        const auto& sa = g.samples1D[f + i];
                        const auto& sb = g.samples1D[f + i + 1];
                        if (p >= sa.coord && p <= sb.coord)
                        {
                            const f32 span = sb.coord - sa.coord;
                            const f32 alpha = span > 1e-5f ? (p - sa.coord) / span : 0.0f;
                            thread_local Pose pa, pb;
                            RootMotionDelta rmA{}, rmB{};
                            sampleAtPhase(sa.clipId, pa, curA, rm ? &rmA : nullptr, alpha < 0.5f);
                            sampleAtPhase(sb.clipId, pb, curB, rm ? &rmB : nullptr, alpha >= 0.5f);
                            blendPoses(pa, pb, alpha, dst);
                            if (rm) *rm = blendRm(rmA, rmB, alpha);
                            blended = true;
                            break;
                        }
                    }
                    if (!blended) dst.setRestPose(skel);
                }
                if (fireEv) emitStateEvents(st, tPrev, tCurr, dur, step);
                return;
            }
            if (st.kind == AnimStateKind::Blend2D)
            {
                if (st.sampleCount == 0) { dst.setRestPose(skel); return; }
                const f32 dur = stateDuration(st);
                const f32 phCurr = st.looping ? wrap01(tCurr / dur) : std::clamp(tCurr / dur, 0.0f, 1.0f);
                const f32 phPrev = tPrev >= 0.0f ? (st.looping ? wrap01(tPrev / dur) : std::clamp(tPrev / dur, 0.0f, 1.0f)) : -1.0f;

                auto sampleAtPhase = [&](u64 clipId, Pose& pDst, RootMotionDelta* sRm, bool speaks) {
                    const AnimClipAsset* c = assets.animClip(clipId);
                    if (!c) { pDst.setRestPose(skel); return; }
                    const f32 cdur = (std::max)(c->duration, 1e-4f);
                    const f32 ct = phCurr * cdur;
                    sampleClipFast(skel, *c, ct, pDst, nullptr);
                    if (fireEv && speaks && phPrev >= 0.0f) emitClipEvents(*c, phPrev * cdur, ct, step);
                    if (c->rootMotion)
                    {
                        if (sRm && phPrev >= 0.0f)
                        {
                            const f32 pt = phPrev * cdur;
                            const f32 et = (phCurr < phPrev && c->looping) ? (phCurr + 1.0f) * cdur : ct;
                            *sRm = extractRootMotion(skel, *c, pt, et, nullptr);
                        }
                        stripRootMotionFromPose(skel, *c, pDst, nullptr);
                    }
                };

                Weights w;
                weights2D(st, w);
                const u32 first = static_cast<u32>(std::max_element(w.begin(), w.begin() + st.sampleCount) - w.begin());
                thread_local Pose accum, tmp;
                RootMotionDelta accumRm{};
                f32 accumW = 0.0f;
                for (u32 k = 0; k < st.sampleCount; ++k)
                {
                    const u32 i = k == 0 ? first : k <= first ? k - 1 : k;  // the one that counts most, then the others
                    if (w[i] <= 1e-4f) continue;
                    RootMotionDelta stepRm{};
                    sampleAtPhase(g.samples2D[st.sampleFirst + i].clipId, accumW == 0.0f ? accum : tmp, rm ? &stepRm : nullptr, i == first);
                    accumW += w[i];
                    if (accumW == w[i]) { accumRm = stepRm; continue; }
                    const f32 frac = w[i] / accumW;
                    blendPoses(accum, tmp, frac, accum);
                    if (rm) accumRm = blendRm(accumRm, stepRm, frac);
                }
                if (accumW > 0.0f) { dst = accum; if (rm) *rm = accumRm; }
                else dst.setRestPose(skel);
                if (fireEv) emitStateEvents(st, tPrev, tCurr, dur, step);
                return;
            }
            if (MatchRun* run = st.match && localIdx < lr.matches.size() ? lr.matches[localIdx].get() : nullptr)
            {
                if (tPrev < 0.0f) { peekMatch(*run, *st.match, skel, assets, wish, tCurr, dst); return; }
                playMatch(*run, *st.match, skel, assets, wish, step, dst, rm);
                if (!fireEv) return;
                if (rm && run->led) led = true;
                if (const AnimClipAsset* c = run->clip >= 0 ? assets.animClip(run->set->clips[static_cast<usize>(run->clip)].id) : nullptr) emitClipEvents(*c, run->before, run->time, step);
                emitStateEvents(st, tPrev, tCurr, 1.0f, step);
                return;
            }
            if (AnimGraphPlayer* sub = localIdx < lr.subs.size() ? lr.subs[localIdx].get() : nullptr)
            {
                sub->wish = wish;
                for (usize i = 0; i < sub->outer.size(); ++i) sub->setParam(static_cast<u32>(i), getParam(sub->outer[i], sub->getParam(static_cast<u32>(i))));
                sub->evaluate(step, skel, assets, useInertialGlobal, dst, rm, fireEv ? outAnimEvents : nullptr, nullptr, maskVersion, subDepth + 1);
                if (fireEv && rm && sub->led) led = true;
                for (usize i = 0; i < sub->outer.size(); ++i)  // a trigger that was used in there is used up out here
                    if (sub->outer[i] < params.size() && g.params[sub->outer[i]].type == AnimGraphParamType::Trigger && sub->getParam(static_cast<u32>(i)) == 0.0f) params[sub->outer[i]] = 0.0f;
                return;
            }
            dst.setRestPose(skel);
        };

        // Evaluate each layer in order
        RootMotionDelta totalRm{};
        for (usize li = 0; li < g.layers.size(); ++li)
        {
            const CompiledLayer& cl = g.layers[li];
            AnimGraphLayerRuntime& lr = layers[li];
            if (cl.stateCount == 0) continue;
            if (lr.currentState >= cl.stateCount) lr.currentState = cl.entryState;

            const CompiledState& curStInit = g.states[cl.stateFirst + lr.currentState];
            f32 curStep  = dt * curStInit.speed;
            f32 prevStep = lr.inTransition && lr.prevState < cl.stateCount ? dt * g.states[cl.stateFirst + lr.prevState].speed : 0.0f;
            // The length of a blend changes with its parameters: it goes on at the same place of the step. A loop stays near 0, where numbers are exact.
            const auto keepPlace = [](f32& time, f32& last, f32 now, const CompiledState& st) {
                if (last > 0.0f && last != now) time *= now / last;
                if (st.looping && std::abs(time) > now * 8.0f) time = std::fmod(time, now);
                last = now;
            };
            keepPlace(lr.stateTime, lr.duration, stateDuration(curStInit), curStInit);
            if (lr.inTransition && lr.prevState < cl.stateCount)
            {
                const CompiledState& prevSt = g.states[cl.stateFirst + lr.prevState];
                keepPlace(lr.prevStateTime, lr.prevDuration, stateDuration(prevSt), prevSt);
                if (!lr.fromPicture && prevSt.syncGroup != kInvalidIndex && prevSt.syncGroup == curStInit.syncGroup)
                {
                    // Both take their steps together, at a pace between the two.
                    const f32 u = evalCurveAlpha(lr.transitionCurve, lr.transitionElapsed / (std::max)(lr.transitionDuration, 1e-4f));
                    const f32 pace = prevStep / lr.prevDuration * (1.0f - u) + curStep / lr.duration * u;
                    curStep  = pace * lr.duration;
                    prevStep = pace * lr.prevDuration;
                }
            }
            const f32 prevCurrTime = lr.stateTime;
            const f32 prevOldTime  = lr.prevStateTime;
            lr.stateTime += curStep;
            if (lr.inTransition)
            {
                lr.prevStateTime     += prevStep;
                lr.transitionElapsed += dt;
                if (lr.transitionElapsed >= lr.transitionDuration)
                {
                    lr.inTransition        = false;
                    lr.activeTransitionIdx = kInvalidIndex;
                }
            }

            // Update normalized time & sync group phase
            const f32 curDur = stateDuration(curStInit);
            lr.normalizedTime = curStInit.looping ? wrap01(lr.stateTime / curDur) : std::clamp(lr.stateTime / curDur, 0.0f, 1.0f);
            if (curStInit.syncGroup < kMaxSyncGroupsPerLayer)
                lr.syncPhases[curStInit.syncGroup] = wrap01(lr.stateTime / curDur);

            // Check transitions (bounded at 4 per frame to guarantee termination even for chained instant transitions)
            bool justTransitioned = false;
            // Where a state is, for "at the end": a loop that went round in this frame was there too.
            const auto placeOf = [&](u32 s, f32 before, f32 time) {
                const CompiledState& st = g.states[cl.stateFirst + s];
                if (s < lr.subs.size() && lr.subs[s]) return lr.subs[s]->layers.empty() ? 1.0f : lr.subs[s]->layers[0].normalizedTime;
                const f32 d = stateDuration(st);
                if (!st.looping) return std::clamp(time / d, 0.0f, 1.0f);
                return std::floor(time / d) > std::floor(before / d) ? 1.0f : wrap01(time / d);
            };
            for (u32 stepIter = 0; stepIter < 4; ++stepIter)
            {
                const CompiledState& stNow = g.states[cl.stateFirst + lr.currentState];
                const f32 placeNow = placeOf(lr.currentState, justTransitioned ? lr.stateTime : prevCurrTime, lr.stateTime);

                u32 chosenIdx = kInvalidIndex;
                i32 chosenPri = -2147483647 - 1;

                auto tryRange = [&](u32 first, u32 count, bool fromAny, f32 place) {
                    for (u32 i = 0; i < count; ++i)
                    {
                        const u32 tIdx = first + i;
                        const CompiledTransition& tr = g.transitions[tIdx];
                        if (chosenIdx != kInvalidIndex && tr.priority <= chosenPri) continue;
                        if (fromAny && tr.toState == lr.currentState && !tr.canTransitionToSelf) continue;
                        if (tr.hasExitTime && place < tr.exitTime) continue;
                        if (!evalConditionOps(g, tr.condFirst, tr.condCount, params, propValues, factValues)) continue;
                        chosenIdx = tIdx;
                        chosenPri = tr.priority;
                    }
                };

                if (!lr.inTransition)
                {
                    tryRange(cl.anyTransFirst, cl.anyTransCount, true, placeNow);
                    tryRange(stNow.transFirst, stNow.transCount, false, placeNow);
                }
                else if (lr.activeInterrupt != AnimInterruptMode::None)
                {
                    if (lr.activeInterrupt == AnimInterruptMode::Current || lr.activeInterrupt == AnimInterruptMode::Both)
                    {
                        tryRange(cl.anyTransFirst, cl.anyTransCount, true, placeNow);
                        if (lr.prevState < cl.stateCount)
                            // The way that is being gone is one of them; it is no reason to begin again.
                            tryRange(g.states[cl.stateFirst + lr.prevState].transFirst, g.states[cl.stateFirst + lr.prevState].transCount, true, placeOf(lr.prevState, prevOldTime, lr.prevStateTime));
                    }
                    if (lr.activeInterrupt == AnimInterruptMode::Next || lr.activeInterrupt == AnimInterruptMode::Both)
                    {
                        tryRange(cl.anyTransFirst, cl.anyTransCount, true, placeNow);
                        tryRange(stNow.transFirst, stNow.transCount, false, placeNow);
                    }
                }

                if (chosenIdx == kInvalidIndex) break;

                const CompiledTransition& tr = g.transitions[chosenIdx];
                // Consume triggers referenced by this transition
                for (u32 ti = 0; ti < tr.triggerCount; ++ti)
                {
                    const u32 pIdx = g.triggerParamIndices[tr.triggerFirst + ti];
                    if (pIdx < params.size()) params[pIdx] = 0.0f;
                }

                const u32 oldStateIdx = lr.currentState;
                const CompiledState& targetSt = g.states[cl.stateFirst + tr.toState];
                const f32 targetDur = stateDuration(targetSt);
                f32 targetStartTime = 0.0f;
                if (targetSt.syncGroup < kMaxSyncGroupsPerLayer && targetSt.syncGroup == stNow.syncGroup)
                    targetStartTime = lr.syncPhases[targetSt.syncGroup] * targetDur;

                if (outStateEvents && oldStateIdx < cl.stateCount)
                {
                    outStateEvents->push_back({ g.states[cl.stateFirst + oldStateIdx].name, cl.name, false });
                    outStateEvents->push_back({ targetSt.name, cl.name, true });
                }

                if (tr.toState < lr.subs.size() && lr.subs[tr.toState]) lr.subs[tr.toState]->resetToDefaults();  // a graph in a state begins anew
                if (tr.toState < lr.matches.size() && lr.matches[tr.toState]) lr.matches[tr.toState]->restart();
                const bool wantInertial = (tr.curve == AnimTransitionCurve::Inertial) && useInertialGlobal && inertialBlendingEnabled() && (li == 0 || lr.shown > 0.999f);
                lr.fromPicture = lr.hasLastOutput && tr.duration > 1e-4f && (lr.inTransition || lr.inertialState.active || oldStateIdx == tr.toState);
                if (lr.fromPicture) std::swap(lr.picture, lr.lastOutputPose);
                lr.fromShown    = lr.shown;
                lr.prevDuration = lr.duration;
                lr.duration     = 0.0f;
                if (tr.duration <= 1e-4f)
                {
                    lr.inertialState.reset();
                    lr.prevState           = oldStateIdx;
                    lr.prevStateTime       = lr.stateTime;
                    lr.currentState        = tr.toState;
                    lr.stateTime           = targetStartTime;
                    lr.transitionElapsed   = 0.0f;
                    lr.transitionDuration  = 0.0f;
                    lr.inTransition        = false;
                    lr.activeTransitionIdx = kInvalidIndex;
                    lr.shown               = targetSt.kind == AnimStateKind::Empty ? 0.0f : 1.0f;
                    justTransitioned       = true;
                    continue;  // Allow instant transition chains up to 4 hops
                }
                if (wantInertial && lr.hasLastOutput && targetSt.kind != AnimStateKind::Empty)
                {
                    thread_local Pose targetNow, targetNext;
                    constexpr f32 kVelEps = 1.0f / 120.0f;
                    evalState(cl, lr, tr.toState, -1.0f, targetStartTime, 0.0f, targetNow, &lr.curA, &lr.curB, nullptr, false);
                    evalState(cl, lr, tr.toState, -1.0f, targetStartTime + kVelEps * targetSt.speed, 0.0f, targetNext, nullptr, nullptr, nullptr, false);
                    lr.inertialState.start(lr.fromPicture ? lr.picture : lr.lastOutputPose, lr.prevOutputPose, lr.lastDt, targetNow, targetNext, kVelEps, tr.duration);
                    lr.prevState           = oldStateIdx;
                    lr.prevStateTime       = lr.stateTime;
                    lr.currentState        = tr.toState;
                    lr.stateTime           = targetStartTime;
                    lr.transitionElapsed   = tr.duration;
                    lr.transitionDuration  = tr.duration;
                    lr.transitionCurve     = tr.curve;
                    lr.activeInterrupt     = tr.canInterrupt ? tr.interruptMode : AnimInterruptMode::None;
                    lr.inTransition        = false;
                    lr.activeTransitionIdx = kInvalidIndex;
                }
                else
                {
                    lr.inertialState.reset();
                    lr.prevState           = oldStateIdx;
                    lr.prevStateTime       = lr.stateTime;
                    lr.currentState        = tr.toState;
                    lr.stateTime           = targetStartTime;
                    lr.transitionElapsed   = 0.0f;
                    lr.transitionDuration  = tr.duration;
                    lr.transitionCurve     = tr.curve;
                    lr.activeInterrupt     = tr.canInterrupt ? tr.interruptMode : AnimInterruptMode::None;
                    lr.inTransition        = true;
                    lr.activeTransitionIdx = chosenIdx;
                }
                justTransitioned = true;
                break;
            }

            // Refresh normalized time after transitions
            const CompiledState& curSt = g.states[cl.stateFirst + lr.currentState];
            const f32 finalDur = stateDuration(curSt);
            lr.normalizedTime = curSt.looping ? wrap01(lr.stateTime / finalDur) : std::clamp(lr.stateTime / finalDur, 0.0f, 1.0f);
            if (curSt.syncGroup < kMaxSyncGroupsPerLayer)
                lr.syncPhases[curSt.syncGroup] = wrap01(lr.stateTime / finalDur);

            // Fast skip for upper layers in Empty state when not transitioning
            if (li > 0 && curSt.kind == AnimStateKind::Empty && !lr.inTransition)
            {
                lr.shown         = 0.0f;
                lr.hasLastOutput = false;
                continue;
            }

            Pose& layerOut = (li == 0) ? outPose : lr.scratchPose;
            RootMotionDelta currRm{}, prevRm{};
            const f32 evalPrevT = justTransitioned ? lr.stateTime : prevCurrTime;
            evalState(cl, lr, lr.currentState, evalPrevT, lr.stateTime, curStep, layerOut, &lr.curA, &lr.curB, outRootMotion ? &currRm : nullptr, true);

            f32 layerEmptyAlpha = (li > 0 && curSt.kind == AnimStateKind::Empty) ? 0.0f : 1.0f;
            if (lr.inTransition && lr.prevState < cl.stateCount)
            {
                const f32 u = std::clamp(lr.transitionElapsed / (std::max)(lr.transitionDuration, 1e-4f), 0.0f, 1.0f);
                const f32 alpha = evalCurveAlpha(lr.transitionCurve, u);
                const auto before = [&](Pose& to) {
                    if (lr.fromPicture) to = lr.picture;
                    else evalState(cl, lr, lr.prevState, justTransitioned ? lr.prevStateTime : prevOldTime, lr.prevStateTime, prevStep,
                                   to, &lr.curPrevA, &lr.curPrevB, outRootMotion ? &prevRm : nullptr, false);
                };
                // A layer above can also begin or end with nothing, or with a part of itself: then its weight goes from one to the other.
                const f32 was = li > 0 ? lr.fromShown * (1.0f - alpha) : 1.0f - alpha, is = layerEmptyAlpha * alpha;
                layerEmptyAlpha = li > 0 ? was + is : 1.0f;
                if (is <= 0.0f && li > 0)
                {
                    before(layerOut);
                    currRm = prevRm;
                }
                else if (was > 0.0f)
                {
                    before(lr.scratchPrevPose);
                    const f32 part = is / (was + is);
                    blendPoses(lr.scratchPrevPose, layerOut, part, layerOut);
                    if (outRootMotion && !lr.fromPicture) currRm = blendRm(prevRm, currRm, part);
                }
            }
            lr.shown = layerEmptyAlpha;

            if (lr.inertialState.active)
            {
                if (useInertialGlobal && inertialBlendingEnabled()) lr.inertialState.apply(dt, layerOut);
                else lr.inertialState.reset();
            }

            // The last two poses, only when the next frame can ask for them
            const bool keep = cl.history || lr.inTransition || lr.inertialState.active;
            if (keep)
            {
                std::swap(lr.prevOutputPose, lr.lastOutputPose);
                lr.lastOutputPose = layerOut;
                if (!lr.hasLastOutput) lr.prevOutputPose = layerOut;
            }
            lr.lastDt        = dt;
            lr.hasLastOutput = keep;

            if (li == 0)
            {
                if (outRootMotion) totalRm = currRm;
            }
            else
            {
                const f32 effW = cl.weight * layerEmptyAlpha;
                if (effW <= 1e-6f) continue;

                // Cached per-layer mask weights (zero lock contention on worker threads!)
                if (lr.cachedMaskSkel != skel.id || lr.cachedMaskVersion != maskVersion || lr.cachedMaskWeights.size() != skel.bones.size())
                {
                    lr.cachedMaskSkel    = skel.id;
                    lr.cachedMaskVersion = maskVersion;
                    resolveMaskWeights(skel, cl.maskName, -1, lr.cachedMaskWeights);
                }

                if (cl.additive)
                {
                    if (cl.referenceFromRest || cl.referenceClipId == 0)
                    {
                        lr.scratchRefPose.setRestPose(skel);
                    }
                    else
                    {
                        const AnimClipAsset* refClip = assets.animClip(cl.referenceClipId);
                        if (refClip) sampleClipFast(skel, *refClip, cl.referenceTime, lr.scratchRefPose, nullptr);
                        else lr.scratchRefPose.setRestPose(skel);
                    }
                    applyAdditivePose(outPose, layerOut, lr.scratchRefPose, lr.cachedMaskWeights, effW);
                }
                else
                {
                    blendPoseMasked(outPose, layerOut, lr.cachedMaskWeights, effW);
                }
                if (outRootMotion && currRm.valid) totalRm = blendRm(totalRm, currRm, effW);
            }
        }

        if (outRootMotion) *outRootMotion = totalRm;
    }

    // =================================================================================
    // Save / Restore & Live Editor Diagnostics
    // =================================================================================
    JsonValue AnimGraphPlayer::saveState() const
    {
        JsonValue::Object root;
        if (!graph) return JsonValue(std::move(root));

        JsonValue::Object pObj;
        for (usize i = 0; i < graph->params.size() && i < params.size(); ++i)
            pObj[graph->params[i].name] = params[i];
        root["params"] = JsonValue(std::move(pObj));

        JsonValue::Array lArr;
        for (usize li = 0; li < graph->layers.size() && li < layers.size(); ++li)
        {
            const CompiledLayer& cl = graph->layers[li];
            const AnimGraphLayerRuntime& lr = layers[li];
            JsonValue::Object lo;
            lo["name"] = cl.name;
            if (lr.currentState < cl.stateCount)
                lo["state"] = graph->states[cl.stateFirst + lr.currentState].name;
            lo["time"] = lr.stateTime;
            lo["normalizedTime"] = lr.normalizedTime;
            if (lr.inTransition && lr.prevState < cl.stateCount)
            {
                lo["inTransition"] = true;
                lo["prevState"] = graph->states[cl.stateFirst + lr.prevState].name;
                lo["prevTime"] = lr.prevStateTime;
                lo["transitionElapsed"] = lr.transitionElapsed;
                lo["transitionDuration"] = lr.transitionDuration;
                lo["curve"] = std::string(transitionCurveName(lr.transitionCurve));
                lo["interrupt"] = std::string(interruptModeName(lr.activeInterrupt));
            }
            if (lr.currentState < lr.subs.size() && lr.subs[lr.currentState]) lo["inside"] = lr.subs[lr.currentState]->saveState();
            lArr.emplace_back(std::move(lo));
        }
        root["layers"] = JsonValue(std::move(lArr));
        return JsonValue(std::move(root));
    }

    void AnimGraphPlayer::applySavedState(const JsonValue& saved, const AssetDatabase& assets)
    {
        if (!graph || !saved.isObject()) return;
        prepare(assets);
        const auto timeOf = [](const JsonValue& v, f32 other) { const f32 t = v.asFloat(other); return std::isfinite(t) ? t : other; };
        if (saved["params"].isObject())
        {
            for (const auto& [name, val] : saved["params"].asObject())
                (void)setParamByName(name, val.asFloat());
        }
        if (saved["layers"].isArray())
        {
            for (const JsonValue& lo : saved["layers"].asArray())
            {
                const u32 li = graph->findLayer(lo["name"].asString());
                if (li == kInvalidIndex || li >= layers.size()) continue;
                AnimGraphLayerRuntime& lr = layers[li];
                const u32 st = graph->findState(li, lo["state"].asString());
                if (st != kInvalidIndex)
                {
                    lr.currentState   = st;
                    lr.stateTime      = timeOf(lo["time"], 0.0f);
                    lr.normalizedTime = timeOf(lo["normalizedTime"], 0.0f);
                    if (lo["inside"].isObject() && st < lr.subs.size() && lr.subs[st]) lr.subs[st]->applySavedState(lo["inside"], assets);
                }
                lr.inTransition = lo["inTransition"].asBool(false);
                if (lr.inTransition)
                {
                    const u32 ps = graph->findState(li, lo["prevState"].asString());
                    if (ps != kInvalidIndex)
                    {
                        lr.prevState          = ps;
                        lr.prevStateTime      = timeOf(lo["prevTime"], 0.0f);
                        lr.transitionElapsed  = timeOf(lo["transitionElapsed"], 0.0f);
                        lr.transitionDuration = (std::max)(timeOf(lo["transitionDuration"], 0.2f), 1e-4f);
                        (void)parseCurve(lo["curve"].asString(), lr.transitionCurve);
                        (void)parseInterrupt(lo["interrupt"].asString(), lr.activeInterrupt);
                    }
                    else lr.inTransition = false;
                }
                lr.inertialState.reset();
                lr.hasLastOutput       = false;
                lr.fromPicture         = false;
                lr.duration            = 0.0f;
                lr.prevDuration        = 0.0f;
                lr.activeTransitionIdx = kInvalidIndex;
                const auto seen = [&](u32 s) { return graph->states[graph->layers[li].stateFirst + s].kind == AnimStateKind::Empty ? 0.0f : 1.0f; };
                lr.shown     = seen(lr.currentState);
                lr.fromShown = lr.inTransition ? seen(lr.prevState) : lr.shown;
            }
        }
    }

    TransitionLiveDiag inspectTransitionLive(const CompiledAnimGraph& graph,
                                             const AnimGraphPlayer& player,
                                             u32 layerIdx, u32 transitionIdx)
    {
        TransitionLiveDiag d{};
        if (layerIdx >= graph.layers.size() || layerIdx >= player.layers.size() || transitionIdx >= graph.transitions.size())
            return d;
        const AnimGraphLayerRuntime& lr = player.layers[layerIdx];
        const CompiledTransition& tr = graph.transitions[transitionIdx];

        if (lr.inTransition && lr.activeTransitionIdx == transitionIdx)
        {
            d.active       = true;
            d.conditionMet = true;
            d.progress     = std::clamp(lr.transitionElapsed / (std::max)(lr.transitionDuration, 1e-4f), 0.0f, 1.0f);
            d.reason       = std::format("Active ({:.0f}%)", d.progress * 100.0f);
            return d;
        }

        const bool fromMatches = (tr.fromState == kInvalidIndex) || (tr.fromState == lr.currentState);
        d.conditionMet = evalConditionOps(graph, tr.condFirst, tr.condCount, player.params, player.propValues, player.factValues);
        d.blockedBySelf = (tr.fromState == kInvalidIndex && tr.toState == lr.currentState && !tr.canTransitionToSelf);
        d.blockedByExitTime = tr.hasExitTime && (lr.normalizedTime < tr.exitTime);
        d.blockedByInterrupt = lr.inTransition && (lr.activeInterrupt == AnimInterruptMode::None);

        if (!fromMatches)
            d.reason = "Source state is not active";
        else if (d.blockedBySelf)
            d.reason = "Already in target state (self-transition off)";
        else if (d.blockedByInterrupt)
            d.reason = "Blocked: active transition cannot be interrupted";
        else if (d.blockedByExitTime)
            d.reason = std::format("Waiting for exit time ({:.2f} / {:.2f})", lr.normalizedTime, tr.exitTime);
        else if (!d.conditionMet)
            d.reason = tr.conditionText.empty() ? "Condition is false" : std::format("Condition false: {}", tr.conditionText);
        else
            d.reason = "Ready (higher priority transition won or triggers next frame)";
        return d;
    }

    // =================================================================================
    // Asset I/O, Hot-Reload & Built-In / Project Graphs
    // =================================================================================
    bool saveAnimGraphFile(const std::string& diskPath, const AnimGraphDoc& doc)
    {
        std::error_code ec;
        const std::filesystem::path p(diskPath);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        const std::string text = writeAnimGraph(doc, true);
        const std::string tmp  = diskPath + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f || !f.write(text.data(), static_cast<std::streamsize>(text.size()))) return false;
        }
        std::filesystem::rename(tmp, diskPath, ec);
        return !ec;
    }

    bool updateAnimGraphAsset(AssetDatabase& assets, u64 id, const std::string& jsonText, std::string& outError)
    {
        outError.clear();
        AnimGraphAsset* asset = assets.animGraph(id);
        if (!asset) { outError = "animation graph asset not found"; return false; }

        AnimGraphDoc doc;
        if (!readAnimGraph(jsonText, doc, outError))
        {
            asset->compileError = outError;
            return false;  // Keep previous compiled graph intact!
        }
        auto compiled = compileAnimGraph(doc, assets, outError, true);
        if (!compiled)
        {
            asset->compileError = outError;
            return false;  // Keep previous compiled graph intact!
        }
        asset->name         = doc.name;
        asset->json         = jsonText;
        asset->compiled     = std::move(compiled);
        asset->compileError.clear();
        ++asset->revision;
        return true;
    }

    u64 loadAnimGraphFile(AssetDatabase& assets, const std::string& path)
    {
        std::error_code ec;
        std::string diskPath = path;
        if (!std::filesystem::exists(diskPath, ec) && !assets.contentRoot().empty())
            diskPath = assets.contentRoot() + path;

        // If built-in Hero / Mannequin graph hasn't been written to disk yet, create it cleanly
        if (!std::filesystem::exists(diskPath, ec))
        {
            if (path == kHeroLocomotionGraphPath) return ensureHeroLocomotionGraph(assets);
            if (path == kMannequinLocomotionGraphPath) return ensureMannequinLocomotionGraph(assets);
            return 0;
        }

        std::ifstream f(diskPath, std::ios::binary);
        if (!f) return 0;
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

        AnimGraphAsset asset{};
        asset.name     = std::filesystem::path(path).stem().string();
        asset.filePath = diskPath;
        asset.json     = text;
        asset.lastWrite   = std::filesystem::last_write_time(diskPath, ec);
        asset.hasFileTime = !ec;

        AnimGraphDoc doc;
        std::string err;
        if (readAnimGraph(text, doc, err))
        {
            asset.name = doc.name;
            asset.compiled = compileAnimGraph(doc, assets, err, true);
        }
        if (!asset.compiled)
        {
            asset.compileError = err;
            ACH_LOG_WARN("AnimGraph", "Failed to compile '{}': {}", path, err);
        }
        return assets.addAnimGraph(path, std::move(asset));
    }

    std::vector<std::string> pollAnimGraphHotReload(AssetDatabase& assets)
    {
        std::vector<std::string> reloaded;
        std::error_code ec;
        for (const u64 id : assets.animGraphs())
        {
            AnimGraphAsset* g = assets.animGraph(id);
            if (!g || g->filePath.empty()) continue;
            const auto wt = std::filesystem::last_write_time(g->filePath, ec);
            if (ec) continue;
            if (g->hasFileTime && wt == g->lastWrite) continue;
            g->lastWrite   = wt;
            g->hasFileTime = true;
            std::ifstream f(g->filePath, std::ios::binary);
            if (!f) continue;
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (text == g->json && g->compiled) continue;
            std::string err;
            if (updateAnimGraphAsset(assets, id, text, err))
            {
                reloaded.push_back(g->path);
                ACH_LOG_INFO("AnimGraph", "Hot-reloaded '{}'", g->path);
            }
            else
            {
                ACH_LOG_WARN("AnimGraph", "Hot-reload error in '{}' (keeping last good graph): {}", g->path, err);
            }
        }
        return reloaded;
    }

    // =================================================================================
    // Default / Project Graphs (Starter, Hero Locomotion, Mannequin Locomotion)
    // =================================================================================
    AnimGraphDoc makeStarterAnimGraph(const std::string& name)
    {
        AnimGraphDoc doc{};
        doc.name = name;
        doc.parameters = {
            { "speed", AnimGraphParamType::Float, 0.0f, 0.0f, 10.0f },
            { "grounded", AnimGraphParamType::Bool, 1.0f, 0.0f, 1.0f }
        };
        AnimGraphLayerDef base{};
        base.name       = "Base";
        base.weight     = 1.0f;
        base.entryState = "Idle";
        AnimGraphStateDef idle{};
        idle.id       = doc.nextId++;
        idle.name     = "Idle";
        idle.kind     = AnimStateKind::Clip;
        idle.clipPath = world::kCreatureIdle;
        idle.pos      = { 80.0f, 120.0f };
        base.states.push_back(std::move(idle));
        doc.layers.push_back(std::move(base));
        return doc;
    }

    AnimGraphDoc makeHeroLocomotionGraphDoc()
    {
        AnimGraphDoc doc{};
        doc.name = "HeroLocomotion";
        doc.parameters = {
            { "speed",         AnimGraphParamType::Float,   0.0f,   0.0f, 10.0f },
            { "runThreshold",  AnimGraphParamType::Float,   2.8f,   0.5f,  6.0f },
            { "strafe",        AnimGraphParamType::Float,   0.0f,  -1.0f,  1.0f },
            { "forward",       AnimGraphParamType::Float,   1.0f,  -1.0f,  1.0f },
            { "absTurn",       AnimGraphParamType::Float,   0.0f,   0.0f, 10.0f },
            { "grounded",      AnimGraphParamType::Bool,    1.0f,   0.0f,  1.0f },
            { "airTime",       AnimGraphParamType::Float,   0.0f,   0.0f,  5.0f },
            { "verticalSpeed", AnimGraphParamType::Float,   0.0f, -20.0f, 20.0f },
            { "fallRatio",     AnimGraphParamType::Float,   0.0f,   0.0f,  1.0f },
            { "guarding",      AnimGraphParamType::Bool,    0.0f,   0.0f,  1.0f },
            { "attackTrigger", AnimGraphParamType::Trigger, 0.0f,   0.0f,  1.0f },
            { "comboIndex",    AnimGraphParamType::Int,     0.0f,   0.0f,  2.0f },
            { "slamTrigger",   AnimGraphParamType::Trigger, 0.0f,   0.0f,  1.0f },
            { "wave",          AnimGraphParamType::Float,   0.0f,   0.0f,  1.0f },
        };

        // ---- Layer 0: Locomotion (full body) ----
        AnimGraphLayerDef loco{};
        loco.name       = "Locomotion";
        loco.weight     = 1.0f;
        loco.entryState = "Idle";

        AnimGraphStateDef idle{};
        idle.id       = doc.nextId++;
        idle.name     = "Idle";
        idle.kind     = AnimStateKind::Clip;
        idle.clipPath = world::kCreatureIdle;
        idle.looping  = true;
        idle.pos      = { 60.0f, 140.0f };
        loco.states.push_back(std::move(idle));

        AnimGraphStateDef turn{};
        turn.id        = doc.nextId++;
        turn.name      = "Turn";
        turn.kind      = AnimStateKind::Clip;
        turn.clipPath  = "builtin://anim/hero_turn";
        turn.looping   = true;
        turn.syncGroup = "Locomotion";
        turn.pos       = { 60.0f, 300.0f };
        loco.states.push_back(std::move(turn));

        AnimGraphStateDef walk{};
        walk.id        = doc.nextId++;
        walk.name      = "Walk";
        walk.kind      = AnimStateKind::Blend2D;
        walk.paramX    = "strafe";
        walk.paramY    = "forward";
        walk.looping   = true;
        walk.syncGroup = "Locomotion";
        walk.samples2D = {
            { {  0.0f,  1.0f }, "builtin://anim/hero_walk" },
            { { -1.0f,  0.0f }, "builtin://anim/hero_walk_left" },
            { {  1.0f,  0.0f }, "builtin://anim/hero_walk_right" },
            { {  0.0f, -1.0f }, "builtin://anim/hero_walk_back" },
        };
        walk.pos = { 310.0f, 140.0f };
        loco.states.push_back(std::move(walk));

        AnimGraphStateDef run{};
        run.id        = doc.nextId++;
        run.name      = "Run";
        run.kind      = AnimStateKind::Blend1D;
        run.paramX    = "speed";
        run.looping   = true;
        run.syncGroup = "Locomotion";
        run.samples1D = {
            { 2.8f, "builtin://anim/hero_run" },
            { 7.5f, "builtin://anim/hero_sprint" },
        };
        run.pos = { 560.0f, 140.0f };
        loco.states.push_back(std::move(run));

        AnimGraphStateDef jump{};
        jump.id      = doc.nextId++;
        jump.name    = "Jump";
        jump.kind    = AnimStateKind::Blend1D;
        jump.paramX  = "fallRatio";
        jump.looping = true;
        jump.samples1D = {
            { 0.0f, "builtin://anim/hero_jump_rise" },
            { 1.0f, "builtin://anim/hero_jump_fall" },
        };
        jump.pos = { 310.0f, 310.0f };
        loco.states.push_back(std::move(jump));

        AnimGraphStateDef land{};
        land.id       = doc.nextId++;
        land.name     = "Land";
        land.kind     = AnimStateKind::Clip;
        land.clipPath = "builtin://anim/hero_land";
        land.looping  = false;
        land.pos      = { 560.0f, 310.0f };
        loco.states.push_back(std::move(land));

        auto addTr = [&](AnimGraphLayerDef& layer, std::string from, std::string to, std::string cond, f32 dur,
                         AnimTransitionCurve curve = AnimTransitionCurve::Inertial, bool exitT = false, f32 exitVal = 0.85f, i32 pri = 0) {
            AnimGraphTransitionDef t{};
            t.id          = doc.nextId++;
            t.fromState   = std::move(from);
            t.toState     = std::move(to);
            t.condition   = std::move(cond);
            t.duration    = dur;
            t.curve       = curve;
            t.hasExitTime = exitT;
            t.exitTime    = exitVal;
            t.priority    = pri;
            layer.transitions.push_back(std::move(t));
        };

        addTr(loco, "Idle", "Walk", "speed > 0.15", 0.18f, AnimTransitionCurve::Inertial, false, 0.85f, 2);
        addTr(loco, "Idle", "Turn", "absTurn > 0.35 and speed <= 0.15", 0.15f, AnimTransitionCurve::Inertial, false, 0.85f, 1);
        addTr(loco, "Turn", "Walk", "speed > 0.15", 0.15f, AnimTransitionCurve::Inertial, false, 0.85f, 2);
        addTr(loco, "Turn", "Idle", "absTurn <= 0.2 and speed <= 0.15", 0.18f, AnimTransitionCurve::Inertial, false, 0.85f, 1);
        addTr(loco, "Walk", "Run",  "speed > runThreshold",  0.20f, AnimTransitionCurve::Inertial, false, 0.85f, 3);
        addTr(loco, "Run",  "Walk", "speed < runThreshold",  0.20f, AnimTransitionCurve::Inertial, false, 0.85f, 3);
        addTr(loco, "Walk", "Idle", "speed <= 0.12 and absTurn <= 0.2", 0.20f, AnimTransitionCurve::Inertial, false, 0.85f, 1);
        addTr(loco, "Run",  "Idle", "speed <= 0.12", 0.22f, AnimTransitionCurve::Inertial, false, 0.85f, 1);
        addTr(loco, "*",    "Jump", "grounded == false and (airTime > 0.10 or verticalSpeed > 1.5)", 0.10f, AnimTransitionCurve::Inertial, false, 0.85f, 10);
        addTr(loco, "Jump", "Land", "grounded == true", 0.08f, AnimTransitionCurve::Inertial, false, 0.85f, 8);
        addTr(loco, "Land", "Run",  "speed > runThreshold",  0.12f, AnimTransitionCurve::Inertial, true, 0.25f, 3);
        addTr(loco, "Land", "Walk", "speed > 0.15", 0.12f, AnimTransitionCurve::Inertial, true, 0.35f, 2);
        addTr(loco, "Land", "Idle", "speed <= 0.15", 0.15f, AnimTransitionCurve::Inertial, true, 0.70f, 1);

        doc.layers.push_back(std::move(loco));

        // ---- Layer 1: UpperBody (masked to Spine1 — guard, attacks, wave) ----
        AnimGraphLayerDef upper{};
        upper.name       = "UpperBody";
        upper.mask       = "Spine1";
        upper.weight     = 1.0f;
        upper.entryState = "Empty";

        auto addClipState = [&](AnimGraphLayerDef& layer, std::string name, AnimStateKind kind, std::string clip, bool loop, Vec2 pos) {
            AnimGraphStateDef s{};
            s.id       = doc.nextId++;
            s.name     = std::move(name);
            s.kind     = kind;
            s.clipPath = std::move(clip);
            s.looping  = loop;
            s.pos      = pos;
            layer.states.push_back(std::move(s));
        };

        addClipState(upper, "Empty",      AnimStateKind::Empty, "",                               false, {  80.0f, 140.0f });
        addClipState(upper, "Guard",      AnimStateKind::Clip,  "builtin://anim/creature_guard",  true,  { 310.0f,  60.0f });
        addClipState(upper, "SwingLeft",  AnimStateKind::Clip,  "builtin://anim/creature_swing_left",  false, { 310.0f, 180.0f });
        addClipState(upper, "SwingRight", AnimStateKind::Clip,  "builtin://anim/creature_swing_right", false, { 310.0f, 290.0f });
        addClipState(upper, "Slam",       AnimStateKind::Clip,  "builtin://anim/creature_slam",   false, { 540.0f, 220.0f });
        addClipState(upper, "Wave",       AnimStateKind::Clip,  kHeroWaveClipPath,                true,  { 540.0f,  60.0f });

        addTr(upper, "Empty",      "Guard",      "guarding == true", 0.20f, AnimTransitionCurve::SmoothStep, false, 0.85f, 1);
        addTr(upper, "Guard",      "Empty",      "guarding == false", 0.20f, AnimTransitionCurve::SmoothStep, false, 0.85f, 1);
        addTr(upper, "*",          "SwingLeft",  "attackTrigger == true and comboIndex == 0", 0.08f, AnimTransitionCurve::SmoothStep, false, 0.85f, 10);
        addTr(upper, "*",          "SwingRight", "attackTrigger == true and comboIndex == 1", 0.08f, AnimTransitionCurve::SmoothStep, false, 0.85f, 10);
        addTr(upper, "*",          "Slam",       "slamTrigger == true", 0.08f, AnimTransitionCurve::SmoothStep, false, 0.85f, 12);
        addTr(upper, "SwingLeft",  "Empty",      "", 0.15f, AnimTransitionCurve::SmoothStep, true, 0.90f, 1);
        addTr(upper, "SwingRight", "Empty",      "", 0.15f, AnimTransitionCurve::SmoothStep, true, 0.90f, 1);
        addTr(upper, "Slam",       "Empty",      "", 0.18f, AnimTransitionCurve::SmoothStep, true, 0.90f, 1);
        addTr(upper, "Empty",      "Wave",       "wave > 0.5",  0.20f, AnimTransitionCurve::SmoothStep, false, 0.85f, 2);
        addTr(upper, "Wave",       "Empty",      "wave <= 0.5", 0.20f, AnimTransitionCurve::SmoothStep, false, 0.85f, 2);

        doc.layers.push_back(std::move(upper));
        return doc;
    }

    AnimGraphDoc makeMannequinLocomotionGraphDoc()
    {
        AnimGraphDoc doc{};
        doc.name = "MannequinLocomotion";
        doc.parameters = {
            { "speed",     AnimGraphParamType::Float, 0.5f,  0.0f, 1.5f },
            { "direction", AnimGraphParamType::Float, 0.0f, -1.0f, 1.0f },
            { "wave",      AnimGraphParamType::Float, 0.0f,  0.0f, 1.0f },
        };

        AnimGraphLayerDef base{};
        base.name       = "Locomotion";
        base.weight     = 1.0f;
        base.entryState = "Locomotion";

        AnimGraphStateDef loco{};
        loco.id        = doc.nextId++;
        loco.name      = "Locomotion";
        loco.kind      = AnimStateKind::Blend1D;
        loco.paramX    = "speed";
        loco.looping   = true;
        loco.syncGroup = "Locomotion";
        loco.samples1D = {
            { 0.0f, "builtin://anim/idle" },
            { 0.5f, "builtin://anim/walk" },
            { 1.0f, "builtin://anim/run"  },
        };
        loco.pos = { 100.0f, 120.0f };
        base.states.push_back(std::move(loco));

        AnimGraphStateDef wave{};
        wave.id       = doc.nextId++;
        wave.name     = "Wave";
        wave.kind     = AnimStateKind::Clip;
        wave.clipPath = "builtin://anim/wave";
        wave.looping  = true;
        wave.pos      = { 360.0f, 120.0f };
        base.states.push_back(std::move(wave));

        AnimGraphTransitionDef t1{};
        t1.id        = doc.nextId++;
        t1.fromState = "Locomotion";
        t1.toState   = "Wave";
        t1.condition = "wave > 0.5";
        t1.duration  = 0.25f;
        t1.curve     = AnimTransitionCurve::Linear;
        base.transitions.push_back(std::move(t1));

        AnimGraphTransitionDef t2{};
        t2.id        = doc.nextId++;
        t2.fromState = "Wave";
        t2.toState   = "Locomotion";
        t2.condition = "wave < 0.5";
        t2.duration  = 0.25f;
        t2.curve     = AnimTransitionCurve::Linear;
        base.transitions.push_back(std::move(t2));

        doc.layers.push_back(std::move(base));
        return doc;
    }

    u64 ensureHeroLocomotionGraph(AssetDatabase& assets)
    {
        const u64 existingId = AssetDatabase::idFromPath(kHeroLocomotionGraphPath);
        if (const AnimGraphAsset* g = assets.animGraph(existingId); g && g->compiled) return existingId;

        // Ensure all Hero & Combat clips exist before compiling the Hero locomotion graph.
        world::ensureHeroLocomotionClips(assets);
        (void)ensureHeroWaveClip(assets);

        const std::string diskPath = assets.contentRoot() + kHeroLocomotionGraphPath;
        std::error_code ec;
        if (!std::filesystem::exists(diskPath, ec))
        {
            const AnimGraphDoc doc = makeHeroLocomotionGraphDoc();
            if (!saveAnimGraphFile(diskPath, doc))
            {
                // In-memory fallback (e.g. read-only packaged directory)
                AnimGraphAsset a{};
                a.name = doc.name;
                a.json = writeAnimGraph(doc, true);
                std::string err;
                a.compiled = compileAnimGraph(doc, assets, err, true);
                a.compileError = err;
                return assets.addAnimGraph(kHeroLocomotionGraphPath, std::move(a));
            }
        }
        return loadAnimGraphFile(assets, kHeroLocomotionGraphPath);
    }

    u64 ensureMannequinLocomotionGraph(AssetDatabase& assets)
    {
        const u64 existingId = AssetDatabase::idFromPath(kMannequinLocomotionGraphPath);
        if (const AnimGraphAsset* g = assets.animGraph(existingId); g && g->compiled) return existingId;

        if (!assets.animClip(AssetDatabase::idFromPath("builtin://anim/idle")))
            (void)registerBuiltinCharacter(assets);

        const std::string diskPath = assets.contentRoot() + kMannequinLocomotionGraphPath;
        std::error_code ec;
        if (!std::filesystem::exists(diskPath, ec))
        {
            const AnimGraphDoc doc = makeMannequinLocomotionGraphDoc();
            if (!saveAnimGraphFile(diskPath, doc))
            {
                AnimGraphAsset a{};
                a.name = doc.name;
                a.json = writeAnimGraph(doc, true);
                std::string err;
                a.compiled = compileAnimGraph(doc, assets, err, true);
                a.compileError = err;
                return assets.addAnimGraph(kMannequinLocomotionGraphPath, std::move(a));
            }
        }
        return loadAnimGraphFile(assets, kMannequinLocomotionGraphPath);
    }
}

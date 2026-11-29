#include <Acheron/Shaders/PrismGraph.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Renderer/SceneRenderer.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace acheron
{
    namespace
    {
        std::string fmtFloat(f32 v)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.4f", v);
            return buf;
        }

        std::string fmtVec3(const Vec3& v)
        {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "float3(%.4f, %.4f, %.4f)", v.x, v.y, v.z);
            return buf;
        }

        std::string escapePrismJson(const std::string& s)
        {
            std::string out;
            out.reserve(s.size() + 8);
            for (char c : s)
            {
                if (c == '\\') out += "\\\\";
                else if (c == '"') out += "\\\"";
                else if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else out.push_back(c);
            }
            return out;
        }

        std::string castExpr(const std::string& expr, PrismPinType from, PrismPinType to)
        {
            if (from == to) return expr;
            if (from == PrismPinType::Float && to == PrismPinType::Vec2) return "float2(" + expr + ", " + expr + ")";
            if (from == PrismPinType::Float && to == PrismPinType::Vec3) return "float3(" + expr + ", " + expr + ", " + expr + ")";
            if (from == PrismPinType::Vec2  && to == PrismPinType::Float) return "(" + expr + ").x";
            if (from == PrismPinType::Vec2  && to == PrismPinType::Vec3)  return "float3(" + expr + ", 0.0)";
            if (from == PrismPinType::Vec3  && to == PrismPinType::Float) return "dot(" + expr + ", float3(0.299, 0.587, 0.114))";
            if (from == PrismPinType::Vec3  && to == PrismPinType::Vec2)  return "(" + expr + ").xy";
            return expr;
        }
    }

    PrismNode& PrismGraph::addNode(PrismNodeKind kind, Vec2 pos)
    {
        PrismNode n{};
        n.id   = nextId++;
        n.kind = kind;
        n.pos  = pos;

        auto inPin  = [&](const char* nm, PrismPinType t, Vec3 def = Vec3::zero()) { n.inputs.push_back({ nextId++, nm, t, false, def }); };
        auto outPin = [&](const char* nm, PrismPinType t) { n.outputs.push_back({ nextId++, nm, t, true, Vec3::zero() }); };

        switch (kind)
        {
            case PrismNodeKind::MasterSurface:
                n.title = "Master Surface Output";
                inPin("BaseColor",  PrismPinType::Vec3,  { 0.75f, 0.80f, 0.88f });
                inPin("Metallic",   PrismPinType::Float, { 0.2f, 0.0f, 0.0f });
                inPin("Roughness",  PrismPinType::Float, { 0.25f, 0.0f, 0.0f });
                inPin("Clearcoat",  PrismPinType::Float, { 0.6f, 0.0f, 0.0f });
                inPin("Emissive",   PrismPinType::Vec3,  { 0.0f, 0.0f, 0.0f });
                break;
            case PrismNodeKind::UVCoords:
                n.title = "UV Coords";
                outPin("UV", PrismPinType::Vec2);
                break;
            case PrismNodeKind::Time:
                n.title = "Elapsed Time";
                n.paramFloat = 1.0f;
                outPin("Sec", PrismPinType::Float);
                break;
            case PrismNodeKind::WorldPos:
                n.title = "World Position";
                outPin("XYZ", PrismPinType::Vec3);
                break;
            case PrismNodeKind::WorldNormal:
                n.title = "World Normal";
                outPin("Nrm", PrismPinType::Vec3);
                break;
            case PrismNodeKind::Fresnel:
                n.title = "Fresnel Rim";
                n.paramFloat = 3.2f;
                inPin("Power", PrismPinType::Float, { 3.2f, 0, 0 });
                outPin("Rim", PrismPinType::Float);
                break;
            case PrismNodeKind::ConstFloat:
                n.title = "Scalar Constant";
                n.paramFloat = 0.5f;
                outPin("Val", PrismPinType::Float);
                break;
            case PrismNodeKind::ConstColor:
                n.title = "Color Constant";
                n.paramColor = { 0.18f, 0.86f, 1.0f };
                outPin("RGB", PrismPinType::Vec3);
                break;
            case PrismNodeKind::SampleTexture:
                n.title = "Sample Texture 2D";
                n.paramString = "StoneAshlar_Albedo";
                n.paramVec2   = { 1.0f, 1.0f };
                inPin("UV", PrismPinType::Vec2, { 0, 0, 0 });
                outPin("RGB", PrismPinType::Vec3);
                break;
            case PrismNodeKind::SimplexNoise:
                n.title = "Procedural FBM Noise";
                n.paramFloat = 4.0f;
                inPin("UV", PrismPinType::Vec2, { 0, 0, 0 });
                inPin("Scale", PrismPinType::Float, { 4.0f, 0, 0 });
                outPin("Noise", PrismPinType::Float);
                break;
            case PrismNodeKind::VoronoiCells:
                n.title = "Voronoi Energy Cells";
                n.paramFloat = 5.0f;
                inPin("UV", PrismPinType::Vec2, { 0, 0, 0 });
                inPin("Scale", PrismPinType::Float, { 5.0f, 0, 0 });
                outPin("Edges", PrismPinType::Float);
                break;
            case PrismNodeKind::CheckerPattern:
                n.title = "Checker Pattern";
                n.paramFloat = 6.0f;
                inPin("UV", PrismPinType::Vec2, { 0, 0, 0 });
                outPin("Mask", PrismPinType::Float);
                break;
            case PrismNodeKind::WavePulse:
                n.title = "Sine Wave Pulse";
                n.paramFloat = 2.4f;
                inPin("Phase", PrismPinType::Float, { 0.0f, 0, 0 });
                outPin("Pulse", PrismPinType::Float);
                break;
            case PrismNodeKind::PannerUV:
                n.title = "UV Panner";
                n.paramVec2 = { 0.25f, 0.40f };
                inPin("UV", PrismPinType::Vec2, { 0, 0, 0 });
                inPin("Time", PrismPinType::Float, { 0, 0, 0 });
                outPin("UV", PrismPinType::Vec2);
                break;
            case PrismNodeKind::Add:
                n.title = "Add";
                inPin("A", PrismPinType::Vec3, { 0, 0, 0 });
                inPin("B", PrismPinType::Vec3, { 0, 0, 0 });
                outPin("Out", PrismPinType::Vec3);
                break;
            case PrismNodeKind::Subtract:
                n.title = "Subtract";
                inPin("A", PrismPinType::Vec3, { 1, 1, 1 });
                inPin("B", PrismPinType::Vec3, { 0, 0, 0 });
                outPin("Out", PrismPinType::Vec3);
                break;
            case PrismNodeKind::Multiply:
                n.title = "Multiply";
                inPin("A", PrismPinType::Vec3, { 1, 1, 1 });
                inPin("B", PrismPinType::Vec3, { 1, 1, 1 });
                outPin("Out", PrismPinType::Vec3);
                break;
            case PrismNodeKind::Lerp:
                n.title = "Blend (Lerp)";
                inPin("A", PrismPinType::Vec3, { 0.1f, 0.12f, 0.16f });
                inPin("B", PrismPinType::Vec3, { 0.2f, 0.90f, 1.0f });
                inPin("Alpha", PrismPinType::Float, { 0.5f, 0, 0 });
                outPin("Out", PrismPinType::Vec3);
                break;
            case PrismNodeKind::Smoothstep:
                n.title = "Smoothstep";
                n.paramFloat  = 0.2f;
                n.paramFloatB = 0.8f;
                inPin("X", PrismPinType::Float, { 0.5f, 0, 0 });
                outPin("Out", PrismPinType::Float);
                break;
            case PrismNodeKind::Clamp:
                n.title = "Clamp";
                n.paramFloat  = 0.0f;
                n.paramFloatB = 1.0f;
                inPin("X", PrismPinType::Float, { 0.5f, 0, 0 });
                outPin("Out", PrismPinType::Float);
                break;
            case PrismNodeKind::Pow:
                n.title = "Power";
                n.paramFloat = 2.0f;
                inPin("Base", PrismPinType::Float, { 0.5f, 0, 0 });
                inPin("Exp",  PrismPinType::Float, { 2.0f, 0, 0 });
                outPin("Out", PrismPinType::Float);
                break;
        }
        nodes.push_back(std::move(n));
        return nodes.back();
    }

    void PrismGraph::removeNode(u32 nodeId)
    {
        auto* n = findNode(nodeId);
        if (!n || n->kind == PrismNodeKind::MasterSurface) return;
        std::erase_if(links, [&](const PrismLink& l) { return l.fromNode == nodeId || l.toNode == nodeId; });
        std::erase_if(nodes, [&](const PrismNode& nd) { return nd.id == nodeId; });
    }

    void PrismGraph::addLink(u32 fromNode, u32 fromPinIndex, u32 toNode, u32 toPinIndex)
    {
        const auto* fn = findNode(fromNode);
        const auto* tn = findNode(toNode);
        if (!fn || !tn || fromNode == toNode) return;
        if (fromPinIndex >= fn->outputs.size() || toPinIndex >= tn->inputs.size()) return;

        const u32 toPinId = tn->inputs[toPinIndex].id;
        std::erase_if(links, [&](const PrismLink& l) { return l.toNode == toNode && l.toPin == toPinId; });

        links.push_back(PrismLink{
            .id       = nextId++,
            .fromNode = fromNode,
            .fromPin  = fn->outputs[fromPinIndex].id,
            .toNode   = toNode,
            .toPin    = toPinId
        });
    }

    void PrismGraph::removeLink(u32 linkId)
    {
        std::erase_if(links, [&](const PrismLink& l) { return l.id == linkId; });
    }

    void PrismGraph::clear()
    {
        nodes.clear();
        links.clear();
        nextId = 1;
    }

    PrismNode* PrismGraph::findNode(u32 id)
    {
        for (auto& n : nodes) if (n.id == id) return &n;
        return nullptr;
    }

    const PrismNode* PrismGraph::findNode(u32 id) const
    {
        for (const auto& n : nodes) if (n.id == id) return &n;
        return nullptr;
    }

    std::string PrismGraph::generateHlsl(const AssetManager* assets) const
    {
        const PrismNode* master = nullptr;
        for (const auto& n : nodes)
            if (n.kind == PrismNodeKind::MasterSurface) { master = &n; break; }

        std::ostringstream body;
        std::unordered_set<u32> emitted;
        std::unordered_set<u32> visiting;

        auto emitNode = [&](auto&& self, u32 nodeId) -> std::pair<std::string, PrismPinType> {
            const auto* n = findNode(nodeId);
            if (!n || n->outputs.empty()) return { "0.0", PrismPinType::Float };

            const std::string varName = "p_n" + std::to_string(n->id);
            const PrismPinType outType = n->outputs[0].type;
            if (emitted.contains(nodeId) || visiting.contains(nodeId)) return { varName, outType };
            visiting.insert(nodeId);

            auto resolveInput = [&](usize idx, PrismPinType expected, const std::string& fallback) -> std::string {
                if (idx >= n->inputs.size()) return fallback;
                const u32 targetPin = n->inputs[idx].id;
                for (const auto& lk : links)
                {
                    if (lk.toNode == nodeId && lk.toPin == targetPin)
                    {
                        auto [srcVar, srcType] = self(self, lk.fromNode);
                        return castExpr(srcVar, srcType, expected);
                    }
                }
                return fallback;
            };

            const char* hlslT = (outType == PrismPinType::Float) ? "float" :
                                (outType == PrismPinType::Vec2)  ? "float2" : "float3";

            std::string expr = "0.0";
            switch (n->kind)
            {
                case PrismNodeKind::UVCoords:
                    expr = "input.uv";
                    break;
                case PrismNodeKind::Time:
                    expr = "(gCameraPosAndTime.w * " + fmtFloat(n->paramFloat) + ")";
                    break;
                case PrismNodeKind::WorldPos:
                    expr = "input.worldPos";
                    break;
                case PrismNodeKind::WorldNormal:
                    expr = "N";
                    break;
                case PrismNodeKind::Fresnel:
                {
                    const std::string pw = resolveInput(0, PrismPinType::Float, fmtFloat(n->paramFloat));
                    expr = "pow(saturate(1.0 - max(dot(N, V), 0.0)), max(" + pw + ", 0.1))";
                    break;
                }
                case PrismNodeKind::ConstFloat:
                    expr = fmtFloat(n->paramFloat);
                    break;
                case PrismNodeKind::ConstColor:
                    expr = fmtVec3(n->paramColor);
                    break;
                case PrismNodeKind::SampleTexture:
                {
                    const std::string uv = resolveInput(0, PrismPinType::Vec2, "input.uv");
                    std::string texIdxExpr = "gTextureIndices.x";
                    if (assets && !n->paramString.empty())
                    {
                        const TextureHandle th = assets->findTexture(n->paramString);
                        if (th.isValid())
                        {
                            const u32 bindIdx = assets->bindlessIndexOf(th, 0);
                            if (bindIdx < 256) texIdxExpr = std::to_string(bindIdx) + "u";
                        }
                    }
                    expr = "gTextures[NonUniformResourceIndex(" + texIdxExpr + ")].Sample(gAnisoWrap, (" + uv +
                           ") * float2(" + fmtFloat(n->paramVec2.x) + ", " + fmtFloat(n->paramVec2.y) + ")).rgb";
                    break;
                }
                case PrismNodeKind::SimplexNoise:
                {
                    const std::string uv = resolveInput(0, PrismPinType::Vec2, "input.uv");
                    const std::string sc = resolveInput(1, PrismPinType::Float, fmtFloat(n->paramFloat));
                    expr = "Fbm2D((" + uv + ") * (" + sc + "))";
                    break;
                }
                case PrismNodeKind::VoronoiCells:
                {
                    const std::string uv = resolveInput(0, PrismPinType::Vec2, "input.uv");
                    const std::string sc = resolveInput(1, PrismPinType::Float, fmtFloat(n->paramFloat));
                    expr = "PrismVoronoi((" + uv + ") * (" + sc + "))";
                    break;
                }
                case PrismNodeKind::CheckerPattern:
                {
                    const std::string uv = resolveInput(0, PrismPinType::Vec2, "input.uv");
                    expr = "PrismChecker((" + uv + ") * " + fmtFloat(n->paramFloat) + ")";
                    break;
                }
                case PrismNodeKind::WavePulse:
                {
                    const std::string ph = resolveInput(0, PrismPinType::Float, "gCameraPosAndTime.w");
                    expr = "(0.5 + 0.5 * sin((" + ph + ") * " + fmtFloat(n->paramFloat) + "))";
                    break;
                }
                case PrismNodeKind::PannerUV:
                {
                    const std::string uv = resolveInput(0, PrismPinType::Vec2, "input.uv");
                    const std::string tm = resolveInput(1, PrismPinType::Float, "gCameraPosAndTime.w");
                    expr = "((" + uv + ") + float2(" + fmtFloat(n->paramVec2.x) + ", " + fmtFloat(n->paramVec2.y) + ") * (" + tm + "))";
                    break;
                }
                case PrismNodeKind::Add:
                {
                    const std::string a = resolveInput(0, PrismPinType::Vec3, "float3(0,0,0)");
                    const std::string b = resolveInput(1, PrismPinType::Vec3, "float3(0,0,0)");
                    expr = "((" + a + ") + (" + b + "))";
                    break;
                }
                case PrismNodeKind::Subtract:
                {
                    const std::string a = resolveInput(0, PrismPinType::Vec3, "float3(1,1,1)");
                    const std::string b = resolveInput(1, PrismPinType::Vec3, "float3(0,0,0)");
                    expr = "((" + a + ") - (" + b + "))";
                    break;
                }
                case PrismNodeKind::Multiply:
                {
                    const std::string a = resolveInput(0, PrismPinType::Vec3, "float3(1,1,1)");
                    const std::string b = resolveInput(1, PrismPinType::Vec3, "float3(1,1,1)");
                    expr = "((" + a + ") * (" + b + "))";
                    break;
                }
                case PrismNodeKind::Lerp:
                {
                    const std::string a = resolveInput(0, PrismPinType::Vec3, fmtVec3(n->inputs[0].defaultValue));
                    const std::string b = resolveInput(1, PrismPinType::Vec3, fmtVec3(n->inputs[1].defaultValue));
                    const std::string t = resolveInput(2, PrismPinType::Float, fmtFloat(n->inputs[2].defaultValue.x));
                    expr = "lerp(" + a + ", " + b + ", saturate(" + t + "))";
                    break;
                }
                case PrismNodeKind::Smoothstep:
                {
                    const std::string x = resolveInput(0, PrismPinType::Float, "0.5");
                    expr = "smoothstep(" + fmtFloat(n->paramFloat) + ", " + fmtFloat(n->paramFloatB) + ", " + x + ")";
                    break;
                }
                case PrismNodeKind::Clamp:
                {
                    const std::string x = resolveInput(0, PrismPinType::Float, "0.5");
                    expr = "clamp(" + x + ", " + fmtFloat(n->paramFloat) + ", " + fmtFloat(n->paramFloatB) + ")";
                    break;
                }
                case PrismNodeKind::Pow:
                {
                    const std::string b = resolveInput(0, PrismPinType::Float, "0.5");
                    const std::string e = resolveInput(1, PrismPinType::Float, fmtFloat(n->paramFloat));
                    expr = "pow(max(" + b + ", 1e-4), " + e + ")";
                    break;
                }
                default: break;
            }

            body << "    " << hlslT << " " << varName << " = " << expr << ";\n";
            visiting.erase(nodeId);
            emitted.insert(nodeId);
            return { varName, outType };
        };

        auto resolveMaster = [&](usize idx, PrismPinType expected, const std::string& def) -> std::string {
            if (!master || idx >= master->inputs.size()) return def;
            const u32 targetPin = master->inputs[idx].id;
            for (const auto& lk : links)
            {
                if (lk.toNode == master->id && lk.toPin == targetPin)
                {
                    auto [v, t] = emitNode(emitNode, lk.fromNode);
                    return castExpr(v, t, expected);
                }
            }
            return def;
        };

        const std::string outBase = resolveMaster(0, PrismPinType::Vec3,  "gBaseColor.rgb");
        const std::string outMet  = resolveMaster(1, PrismPinType::Float, "gPbrParams.x");
        const std::string outRgh  = resolveMaster(2, PrismPinType::Float, "gPbrParams.y");
        const std::string outCc   = resolveMaster(3, PrismPinType::Float, "gClearcoatAndUvOffset.x");
        const std::string outEmi  = resolveMaster(4, PrismPinType::Vec3,  "float3(0.0, 0.0, 0.0)");

        std::ostringstream hlsl;
        hlsl << "// Auto-generated by Acheron Prism Node Shader Graph: " << name << "\n"
             << "#include \"Common.hlsli\"\n\n"
             << "StructuredBuffer<GpuLight> gLights : register(t0, space0);\n"
             << "Texture2D<float> gShadowMap : register(t1, space0);\n"
             << "Texture2D gTextures[256] : register(t0, space1);\n"
             << "SamplerState gAnisoWrap : register(s0);\n"
             << "SamplerState gLinearClamp : register(s1);\n"
             << "SamplerComparisonState gShadowCmp : register(s2);\n\n"
             << "struct PSInput {\n"
             << "    float4 svPos : SV_Position; float3 worldPos : TEXCOORD0;\n"
             << "    float3 normal : TEXCOORD1; float3 tangent : TEXCOORD2; float3 bitangent : TEXCOORD3;\n"
             << "    float2 uv : TEXCOORD4; float viewDepth : TEXCOORD5; float4 color : COLOR0;\n"
             << "};\n\n"
             << "float PrismVoronoi(float2 x) {\n"
             << "    float2 n = floor(x); float2 f = frac(x);\n"
             << "    float md = 8.0, md2 = 8.0;\n"
             << "    for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {\n"
             << "        float2 g = float2(i, j);\n"
             << "        float2 o = float2(Hash21(n + g), Hash21(n + g + 19.7));\n"
             << "        o = 0.5 + 0.42 * sin(gCameraPosAndTime.w * 1.1 + 6.2831 * o);\n"
             << "        float d = length(g + o - f);\n"
             << "        if (d < md) { md2 = md; md = d; } else if (d < md2) { md2 = d; }\n"
             << "    }\n"
             << "    return smoothstep(0.18, 0.02, md2 - md);\n"
             << "}\n\n"
             << "float PrismChecker(float2 uv) {\n"
             << "    float2 c = floor(uv);\n"
             << "    return fmod(abs(c.x + c.y), 2.0);\n"
             << "}\n\n"
             << "float4 PSMain(PSInput input, bool isFrontFace : SV_IsFrontFace) : SV_Target {\n"
             << "    float3 N = normalize(input.normal); if (!isFrontFace) N = -N;\n"
             << "    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);\n"
             << "    float3 sunDir = normalize(gSunDirAndIntensity.xyz);\n\n"
             << "    // --- Evaluated Prism Shader Graph ---\n"
             << body.str()
             << "    float3 albedo    = saturate(" << outBase << ");\n"
             << "    float  metallic  = saturate(" << outMet  << ");\n"
             << "    float  roughness = clamp("    << outRgh  << ", 0.04, 1.0);\n"
             << "    float  clearcoat = saturate(" << outCc   << ");\n"
             << "    float3 emissive  = max("      << outEmi  << ", 0.0);\n\n"
             << "    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);\n"
             << "    float3 directLo = EvaluatePbrDirect(N, V, sunDir, gSunColorAndShadowBias.rgb * gSunDirAndIntensity.w, albedo, metallic, roughness, F0, clearcoat, 0.08);\n"
             << "    float NdotV = max(dot(N, V), 1e-4);\n"
             << "    float3 R = reflect(-V, N);\n"
             << "    float3 F_ibl = FresnelSchlickRoughness(NdotV, F0, roughness);\n"
             << "    float3 envRefl = EvaluateProceduralSky(R, sunDir, gSkyZenithAndAmbient.rgb, gSkyHorizonAndFogStart.rgb, gGroundColorAndFogDens.rgb, gSunColorAndShadowBias.rgb, false, gCameraPosAndTime.w, gCloudAndWindParams.x * 0.5);\n"
             << "    float3 ambientLo = (albedo * (1.0 - F_ibl) * (1.0 - metallic) * gSkyHorizonAndFogStart.rgb + envRefl * F_ibl) * gSkyZenithAndAmbient.w;\n"
             << "    float3 color = directLo + ambientLo + emissive;\n"
             << "    if (gUvAndSelection.z > 0.5) color += float3(1.0, 0.56, 0.12) * (0.1 + pow(1.0 - NdotV, 2.5) * 0.7);\n"
             << "    return float4(color, 1.0);\n"
             << "}\n";

        return hlsl.str();
    }

    Result<void> PrismGraph::compileAndApply(SceneRenderer& renderer, AssetManager& assets)
    {
        lastGeneratedHlsl = generateHlsl(&assets);
        auto res = renderer.compileCustomMaterialShader(name, lastGeneratedHlsl);
        if (!res)
        {
            lastCompileOk = false;
            lastCompileStatus = "DXC Error: " + res.error();
            return std::unexpected(res.error());
        }

        MaterialHandle mh = assets.findMaterial(targetMaterialName);
        if (!mh.isValid())
        {
            Material m{};
            m.name = targetMaterialName;
            m.prismShaderName = name;
            assets.createMaterial(std::move(m));
        }
        else if (auto* m = assets.getMaterial(mh))
        {
            m->prismShaderName = name;
        }

        lastCompileOk = true;
        lastCompileStatus = "Compiled HLSL SM 6.0 -> Live DX12 PSO '" + name + "' bound to '" + targetMaterialName + "'!";
        return {};
    }

    Result<void> PrismGraph::saveToFile(const std::string& path) const
    {
        std::error_code ec;
        const std::filesystem::path p(path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);

        std::ostringstream out;
        out << std::fixed << std::setprecision(4);
        out << "{\n"
            << "  \"format\": \"AcheronPrism\",\n"
            << "  \"version\": 2,\n"
            << "  \"name\": \"" << escapePrismJson(name) << "\",\n"
            << "  \"targetMaterialName\": \"" << escapePrismJson(targetMaterialName) << "\",\n"
            << "  \"nodes\": [\n";

        for (usize i = 0; i < nodes.size(); ++i)
        {
            const auto& n = nodes[i];
            out << "    {\n"
                << "      \"id\": " << n.id << ",\n"
                << "      \"kind\": " << static_cast<int>(n.kind) << ",\n"
                << "      \"title\": \"" << escapePrismJson(n.title) << "\",\n"
                << "      \"pos\": [" << n.pos.x << ", " << n.pos.y << "],\n"
                << "      \"paramFloat\": " << n.paramFloat << ",\n"
                << "      \"paramFloatB\": " << n.paramFloatB << ",\n"
                << "      \"paramColor\": [" << n.paramColor.x << ", " << n.paramColor.y << ", " << n.paramColor.z << "],\n"
                << "      \"paramVec2\": [" << n.paramVec2.x << ", " << n.paramVec2.y << "],\n"
                << "      \"paramString\": \"" << escapePrismJson(n.paramString) << "\"\n"
                << "    }" << (i + 1 < nodes.size() ? "," : "") << "\n";
        }
        out << "  ],\n"
            << "  \"links\": [\n";

        bool firstLink = true;
        for (const auto& l : links)
        {
            const auto* fn = findNode(l.fromNode);
            const auto* tn = findNode(l.toNode);
            if (!fn || !tn) continue;
            i32 fIdx = -1, tIdx = -1;
            for (usize i = 0; i < fn->outputs.size(); ++i) if (fn->outputs[i].id == l.fromPin) fIdx = static_cast<i32>(i);
            for (usize i = 0; i < tn->inputs.size();  ++i) if (tn->inputs[i].id  == l.toPin)   tIdx = static_cast<i32>(i);
            if (fIdx < 0 || tIdx < 0) continue;

            if (!firstLink) out << ",\n";
            firstLink = false;
            out << "    { \"fromNode\": " << l.fromNode << ", \"fromPinIdx\": " << fIdx
                << ", \"toNode\": " << l.toNode << ", \"toPinIdx\": " << tIdx << " }";
        }
        out << "\n  ]\n}\n";

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return std::unexpected("Failed to open Prism file for writing: " + path);
        const std::string text = out.str();
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!f.good()) return std::unexpected("Failed to write Prism file: " + path);
        return {};
    }

    Result<void> PrismGraph::loadFromFile(const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f) return std::unexpected("Failed to open Prism file: " + path);
        std::ostringstream ss;
        ss << f.rdbuf();

        auto parsed = JsonValue::parse(ss.str());
        if (!parsed || !parsed->isObject())
            return std::unexpected("Invalid .achprism JSON: " + path);

        const auto& root = *parsed;
        clear();
        if (root.contains("name"))               name = root["name"].asString();
        if (root.contains("targetMaterialName")) targetMaterialName = root["targetMaterialName"].asString();

        std::unordered_map<u32, u32> oldToNewId;
        if (root.contains("nodes") && root["nodes"].isArray())
        {
            for (const auto& jn : root["nodes"].asArray())
            {
                if (!jn.isObject()) continue;
                const u32 oldId = jn["id"].asUint(0);
                const auto kind = static_cast<PrismNodeKind>(jn["kind"].asInt(0));
                Vec2 pos{ 0.0f, 0.0f };
                if (jn.contains("pos") && jn["pos"].size() >= 2)
                    pos = { jn["pos"][0].asFloat(), jn["pos"][1].asFloat() };

                PrismNode& nd = addNode(kind, pos);
                if (jn.contains("title") && !jn["title"].asString().empty())
                    nd.title = jn["title"].asString();
                if (jn.contains("paramFloat"))  nd.paramFloat  = jn["paramFloat"].asFloat(nd.paramFloat);
                if (jn.contains("paramFloatB")) nd.paramFloatB = jn["paramFloatB"].asFloat(nd.paramFloatB);
                if (jn.contains("paramColor") && jn["paramColor"].size() >= 3)
                    nd.paramColor = { jn["paramColor"][0].asFloat(), jn["paramColor"][1].asFloat(), jn["paramColor"][2].asFloat() };
                if (jn.contains("paramVec2") && jn["paramVec2"].size() >= 2)
                    nd.paramVec2 = { jn["paramVec2"][0].asFloat(), jn["paramVec2"][1].asFloat() };
                if (jn.contains("paramString")) nd.paramString = jn["paramString"].asString();
                oldToNewId[oldId] = nd.id;
            }
        }

        if (root.contains("links") && root["links"].isArray())
        {
            for (const auto& jl : root["links"].asArray())
            {
                if (!jl.isObject()) continue;
                const auto itF = oldToNewId.find(jl["fromNode"].asUint(0));
                const auto itT = oldToNewId.find(jl["toNode"].asUint(0));
                if (itF != oldToNewId.end() && itT != oldToNewId.end())
                {
                    addLink(itF->second, jl["fromPinIdx"].asUint(0), itT->second, jl["toPinIdx"].asUint(0));
                }
            }
        }

        return {};
    }

    PrismGraph PrismGraph::createHoloShieldPreset()
    {
        PrismGraph g;
        g.name = "Prism_HoloShield";
        g.targetMaterialName = "PrismHoloMat";
        g.nodes.reserve(12);

        const u32 uv      = g.addNode(PrismNodeKind::UVCoords,     {  20,  30 }).id;
        const u32 tm      = g.addNode(PrismNodeKind::Time,         {  20, 120 }).id; g.findNode(tm)->paramFloat = 0.65f;
        const u32 panner  = g.addNode(PrismNodeKind::PannerUV,     { 210,  40 }).id; g.findNode(panner)->paramVec2 = { 0.18f, 0.32f };
        const u32 vor     = g.addNode(PrismNodeKind::VoronoiCells, { 410,  40 }).id; g.findNode(vor)->paramFloat = 6.5f;
        const u32 fres    = g.addNode(PrismNodeKind::Fresnel,      { 210, 175 }).id; g.findNode(fres)->paramFloat = 2.6f;
        const u32 colA    = g.addNode(PrismNodeKind::ConstColor,   { 210, 275 }).id; g.findNode(colA)->paramColor = { 0.08f, 0.22f, 0.45f };
        const u32 colGlow = g.addNode(PrismNodeKind::ConstColor,   { 410, 195 }).id; g.findNode(colGlow)->paramColor = { 0.30f, 3.60f, 4.50f };
        const u32 addRim  = g.addNode(PrismNodeKind::Add,          { 600,  95 }).id;
        const u32 mulEmi  = g.addNode(PrismNodeKind::Multiply,     { 775, 130 }).id;
        const u32 master  = g.addNode(PrismNodeKind::MasterSurface,{ 970,  85 }).id;

        g.addLink(uv, 0, panner, 0);
        g.addLink(tm, 0, panner, 1);
        g.addLink(panner, 0, vor, 0);
        g.addLink(vor, 0, addRim, 0);
        g.addLink(fres, 0, addRim, 1);
        g.addLink(addRim, 0, mulEmi, 0);
        g.addLink(colGlow, 0, mulEmi, 1);
        g.addLink(colA, 0, master, 0);
        g.addLink(mulEmi, 0, master, 4);
        return g;
    }

    PrismGraph PrismGraph::createMoltenMagmaPreset()
    {
        PrismGraph g;
        g.name = "Prism_MoltenMagma";
        g.targetMaterialName = "PrismMagmaMat";
        g.nodes.reserve(10);

        const u32 uv     = g.addNode(PrismNodeKind::UVCoords,     {  20,  35 }).id;
        const u32 vor    = g.addNode(PrismNodeKind::VoronoiCells, { 215,  35 }).id; g.findNode(vor)->paramFloat = 5.0f;
        const u32 pulse  = g.addNode(PrismNodeKind::WavePulse,    {  20, 155 }).id; g.findNode(pulse)->paramFloat = 2.8f;
        const u32 dark   = g.addNode(PrismNodeKind::ConstColor,   { 215, 210 }).id; g.findNode(dark)->paramColor = { 0.12f, 0.11f, 0.13f };
        const u32 lava   = g.addNode(PrismNodeKind::ConstColor,   { 415, 165 }).id; g.findNode(lava)->paramColor = { 5.80f, 1.45f, 0.16f };
        const u32 mulCrk = g.addNode(PrismNodeKind::Multiply,     { 420,  45 }).id;
        const u32 mulCol = g.addNode(PrismNodeKind::Multiply,     { 640,  95 }).id;
        const u32 master = g.addNode(PrismNodeKind::MasterSurface,{ 860,  85 }).id;

        g.addLink(uv, 0, vor, 0);
        g.addLink(vor, 0, mulCrk, 0);
        g.addLink(pulse, 0, mulCrk, 1);
        g.addLink(mulCrk, 0, mulCol, 0);
        g.addLink(lava, 0, mulCol, 1);
        g.addLink(dark, 0, master, 0);
        g.addLink(mulCol, 0, master, 4);
        return g;
    }

    PrismGraph PrismGraph::createIridescentCrystalPreset()
    {
        PrismGraph g;
        g.name = "Prism_AetherCrystal";
        g.targetMaterialName = "PrismCrystalMat";
        g.nodes.reserve(10);

        const u32 fres   = g.addNode(PrismNodeKind::Fresnel,      {  40,  40 }).id; g.findNode(fres)->paramFloat = 2.0f;
        const u32 colA   = g.addNode(PrismNodeKind::ConstColor,   {  40, 145 }).id; g.findNode(colA)->paramColor = { 0.14f, 0.65f, 0.96f };
        const u32 colB   = g.addNode(PrismNodeKind::ConstColor,   {  40, 240 }).id; g.findNode(colB)->paramColor = { 0.92f, 0.24f, 0.88f };
        const u32 blend  = g.addNode(PrismNodeKind::Lerp,         { 310, 110 }).id;
        const u32 metal  = g.addNode(PrismNodeKind::ConstFloat,   { 310, 245 }).id; g.findNode(metal)->paramFloat = 0.85f;
        const u32 rough  = g.addNode(PrismNodeKind::ConstFloat,   { 500, 245 }).id; g.findNode(rough)->paramFloat = 0.10f;
        const u32 mulEmi = g.addNode(PrismNodeKind::Multiply,     { 520,  75 }).id;
        const u32 master = g.addNode(PrismNodeKind::MasterSurface,{ 770,  95 }).id;

        g.addLink(colA, 0, blend, 0);
        g.addLink(colB, 0, blend, 1);
        g.addLink(fres, 0, blend, 2);
        g.addLink(blend, 0, mulEmi, 0);
        g.addLink(fres, 0, mulEmi, 1);
        g.addLink(blend, 0, master, 0);
        g.addLink(metal, 0, master, 1);
        g.addLink(rough, 0, master, 2);
        g.addLink(mulEmi, 0, master, 4);
        return g;
    }
}

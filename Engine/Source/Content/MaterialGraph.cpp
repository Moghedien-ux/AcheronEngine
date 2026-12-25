#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <format>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace acheron::content
{
    const char* nodeKindName(MatNodeKind kind) noexcept
    {
        switch (kind)
        {
            case MatNodeKind::PbrOutput:     return "PBR Output";
            case MatNodeKind::ConstantFloat: return "Float";
            case MatNodeKind::ConstantVec3:  return "Color / Vec3";
            case MatNodeKind::TexCoord:      return "TexCoord (UV)";
            case MatNodeKind::Time:          return "Time";
            case MatNodeKind::WorldPos:      return "World Position";
            case MatNodeKind::WorldNormal:   return "World Normal";
            case MatNodeKind::ViewDir:       return "View Direction";
            case MatNodeKind::TextureSample: return "Texture Sample";
            case MatNodeKind::Add:           return "Add";
            case MatNodeKind::Subtract:      return "Subtract";
            case MatNodeKind::Multiply:      return "Multiply";
            case MatNodeKind::Lerp:          return "Lerp";
            case MatNodeKind::Clamp:         return "Clamp 0..1";
            case MatNodeKind::Sin:           return "Sine";
            case MatNodeKind::Power:         return "Power";
            case MatNodeKind::OneMinus:      return "One Minus";
            case MatNodeKind::Fresnel:       return "Fresnel";
            case MatNodeKind::Checker:       return "Checkerboard";
            case MatNodeKind::Noise2D:       return "Value Noise 2D";
            case MatNodeKind::Split:         return "Split XYZ";
            case MatNodeKind::Combine:       return "Combine XYZ";
            default:                         return "Node";
        }
    }

    u32 nodeHeaderColor(MatNodeKind kind) noexcept
    {
        auto pack = [](u32 r, u32 g, u32 b) -> u32 { return (r & 255u) | ((g & 255u) << 8) | ((b & 255u) << 16) | (255u << 24); };
        switch (kind)
        {
            case MatNodeKind::PbrOutput:     return pack(185, 130, 42);
            case MatNodeKind::ConstantFloat:
            case MatNodeKind::ConstantVec3:
            case MatNodeKind::TexCoord:
            case MatNodeKind::Time:
            case MatNodeKind::WorldPos:
            case MatNodeKind::WorldNormal:
            case MatNodeKind::ViewDir:       return pack(48, 108, 168);
            case MatNodeKind::TextureSample:
            case MatNodeKind::Checker:
            case MatNodeKind::Noise2D:
            case MatNodeKind::Fresnel:       return pack(124, 72, 168);
            default:                         return pack(56, 136, 94);
        }
    }

    std::vector<MatPinSpec> nodeInputSpecs(MatNodeKind kind)
    {
        switch (kind)
        {
            case MatNodeKind::PbrOutput:
                return { { "Base Color", MatPinType::Vec3 }, { "Metallic", MatPinType::Float },
                         { "Roughness", MatPinType::Float }, { "Emissive", MatPinType::Vec3 } };
            case MatNodeKind::TextureSample: return { { "UV", MatPinType::Vec2 } };
            case MatNodeKind::Add:
            case MatNodeKind::Subtract:
            case MatNodeKind::Multiply:      return { { "A", MatPinType::Vec3 }, { "B", MatPinType::Vec3 } };
            case MatNodeKind::Lerp:          return { { "A", MatPinType::Vec3 }, { "B", MatPinType::Vec3 }, { "T", MatPinType::Float } };
            case MatNodeKind::Clamp:
            case MatNodeKind::Sin:
            case MatNodeKind::OneMinus:      return { { "X", MatPinType::Vec3 } };
            case MatNodeKind::Power:         return { { "Base", MatPinType::Vec3 }, { "Exp", MatPinType::Float } };
            case MatNodeKind::Fresnel:       return { { "Power", MatPinType::Float } };
            case MatNodeKind::Checker:
            case MatNodeKind::Noise2D:       return { { "UV", MatPinType::Vec2 }, { "Scale", MatPinType::Float } };
            case MatNodeKind::Split:         return { { "XYZ", MatPinType::Vec3 } };
            case MatNodeKind::Combine:       return { { "X", MatPinType::Float }, { "Y", MatPinType::Float }, { "Z", MatPinType::Float } };
            default:                         return {};
        }
    }

    std::vector<MatPinSpec> nodeOutputSpecs(MatNodeKind kind)
    {
        switch (kind)
        {
            case MatNodeKind::PbrOutput:     return {};
            case MatNodeKind::ConstantFloat:
            case MatNodeKind::Time:
            case MatNodeKind::Fresnel:
            case MatNodeKind::Checker:
            case MatNodeKind::Noise2D:       return { { "Value", MatPinType::Float } };
            case MatNodeKind::TexCoord:      return { { "UV", MatPinType::Vec2 } };
            case MatNodeKind::TextureSample: return { { "RGB", MatPinType::Vec3 }, { "Alpha", MatPinType::Float } };
            case MatNodeKind::Split:         return { { "X", MatPinType::Float }, { "Y", MatPinType::Float }, { "Z", MatPinType::Float } };
            default:                         return { { "Out", MatPinType::Vec3 } };
        }
    }

    void ensureValidMaterialGraph(MaterialGraphAsset& graph)
    {
        for (const MatGraphNode& n : graph.nodes)
        {
            if (n.kind == MatNodeKind::PbrOutput) return;
        }
        MatGraphNode out{};
        out.id    = 1;
        out.kind  = MatNodeKind::PbrOutput;
        out.pos   = { 560.0f, 160.0f };
        out.title = "PBR Output";
        graph.nodes.push_back(out);
        graph.nextId = (std::max)(graph.nextId, 10u);
    }

    namespace
    {
        std::string coerce(const std::string& expr, MatPinType from, MatPinType to)
        {
            if (from == to) return expr;
            if (from == MatPinType::Float)
            {
                if (to == MatPinType::Vec2) return std::format("float2({0}, {0})", expr);
                return std::format("float3({0}, {0}, {0})", expr);
            }
            if (from == MatPinType::Vec2)
            {
                if (to == MatPinType::Float) return std::format("({}).x", expr);
                return std::format("float3({}, 0.0)", expr);
            }
            // Vec3 -> Float / Vec2
            if (to == MatPinType::Float) return std::format("({}).x", expr);
            return std::format("({}).xy", expr);
        }

        const char* hlslType(MatPinType t)
        {
            if (t == MatPinType::Float) return "float";
            if (t == MatPinType::Vec2) return "float2";
            return "float3";
        }
    }

    bool generateMaterialGraphHlsl(MaterialGraphAsset& graph, const AssetDatabase& assets,
                                   std::string& outHlsl, std::string& outError, const char* entryInclude)
    {
        ensureValidMaterialGraph(graph);
        outError.clear();

        std::unordered_map<u32, const MatGraphNode*> nodeById;
        const MatGraphNode* outputNode = nullptr;
        for (const MatGraphNode& n : graph.nodes)
        {
            nodeById[n.id] = &n;
            if (n.kind == MatNodeKind::PbrOutput) outputNode = &n;
        }
        if (!outputNode)
        {
            outError = "Graph is missing a PBR Output node.";
            graph.compileError = outError;
            return false;
        }

        // Map (toNode, toSlot) -> incoming link
        auto pinKey = [](u32 nodeId, u32 slot) -> u64 { return (static_cast<u64>(nodeId) << 32) | slot; };
        std::unordered_map<u64, const MatGraphLink*> incoming;
        for (const MatGraphLink& l : graph.links)
        {
            if (nodeById.contains(l.fromNode) && nodeById.contains(l.toNode))
            {
                incoming[pinKey(l.toNode, l.toSlot)] = &l;
            }
        }

        // Post-order DFS from PbrOutput with cycle detection
        std::vector<u32> order;
        std::unordered_map<u32, u8> mark;  // 0=unvisited, 1=visiting, 2=done
        bool hasCycle = false;
        auto dfs = [&](auto& self, u32 id) -> void {
            const u8 m = mark[id];
            if (m == 2) return;
            if (m == 1) { hasCycle = true; return; }
            mark[id] = 1;
            const MatGraphNode* n = nodeById[id];
            const auto inSpecs = nodeInputSpecs(n->kind);
            for (u32 s = 0; s < static_cast<u32>(inSpecs.size()); ++s)
            {
                if (auto it = incoming.find(pinKey(id, s)); it != incoming.end())
                {
                    self(self, it->second->fromNode);
                    if (hasCycle) return;
                }
            }
            mark[id] = 2;
            order.push_back(id);
        };
        dfs(dfs, outputNode->id);
        if (hasCycle)
        {
            outError = "Cycle detected in material graph links.";
            graph.compileError = outError;
            return false;
        }

        std::ostringstream ss;
        ss << "// Auto-generated by Acheron Material Graph Compiler (" << graph.name << ")\n";
        ss << "#define SHADE_TEXTURES 1\n";
        ss << "#define CUSTOM_MATERIAL_GRAPH 1\n";
        ss << "#include \"World/WorldShared.hlsli\"\n\n";
        ss << "float MG_Hash21(float2 p) { p = frac(p * float2(123.34, 456.21)); p += dot(p, p + 45.32); return frac(p.x * p.y); }\n";
        ss << "float MG_Noise2D(float2 p) {\n";
        ss << "    float2 i = floor(p), f = frac(p); f = f * f * (3.0 - 2.0 * f);\n";
        ss << "    float a = MG_Hash21(i), b = MG_Hash21(i + float2(1, 0));\n";
        ss << "    float c = MG_Hash21(i + float2(0, 1)), d = MG_Hash21(i + float2(1, 1));\n";
        ss << "    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);\n";
        ss << "}\n";
        ss << "float MG_Checker(float2 uv, float sc) { float2 c = floor(uv * max(sc, 0.01)); return fmod(abs(c.x + c.y), 2.0); }\n\n";
        ss << "void EvaluateCustomMaterial(float3 worldPos, float3 worldNormal, float3 viewDir, float2 uv, float2 dx, float2 dy, float time,\n";
        ss << "                            inout float3 outBaseColor, inout float outMetallic, inout float outRoughness, inout float3 outEmissive)\n{\n";

        auto varName = [](u32 id, u32 slot) { return std::format("n{}_{}", id, slot); };
        auto readInput = [&](u32 nodeId, u32 slot, MatPinType expected, const std::string& fallback) -> std::string {
            auto it = incoming.find(pinKey(nodeId, slot));
            if (it == incoming.end()) return fallback;
            const MatGraphLink* l = it->second;
            const MatGraphNode* src = nodeById[l->fromNode];
            const auto outs = nodeOutputSpecs(src->kind);
            const u32 outSlot = l->fromSlot < outs.size() ? l->fromSlot : 0u;
            const MatPinType srcType = outs.empty() ? MatPinType::Float : outs[outSlot].type;
            return coerce(varName(src->id, outSlot), srcType, expected);
        };

        for (u32 id : order)
        {
            const MatGraphNode& n = *nodeById[id];
            const auto outs = nodeOutputSpecs(n.kind);
            const std::string v0 = varName(id, 0);

            switch (n.kind)
            {
                case MatNodeKind::ConstantFloat:
                    ss << "    float " << v0 << " = " << std::format("{:.6f}", n.scalar) << ";\n";
                    break;
                case MatNodeKind::ConstantVec3:
                    ss << "    float3 " << v0 << " = float3(" << std::format("{:.6f}, {:.6f}, {:.6f}", n.vec3.x, n.vec3.y, n.vec3.z) << ");\n";
                    break;
                case MatNodeKind::TexCoord:
                    ss << "    float2 " << v0 << " = uv;\n";
                    break;
                case MatNodeKind::Time:
                    ss << "    float " << v0 << " = time * " << std::format("{:.6f}", n.scalar != 0.0f ? n.scalar : 1.0f) << ";\n";
                    break;
                case MatNodeKind::WorldPos:
                    // T10.1: shaders see positions relative to the render origin; graphs get the absolute one
                    ss << "    float3 " << v0 << " = worldPos + float3(g_View.originXZ.z, 0.0, g_View.originXZ.w);\n";
                    break;
                case MatNodeKind::WorldNormal:
                    ss << "    float3 " << v0 << " = worldNormal;\n";
                    break;
                case MatNodeKind::ViewDir:
                    ss << "    float3 " << v0 << " = viewDir;\n";
                    break;
                case MatNodeKind::TextureSample:
                {
                    const std::string uvExpr = readInput(id, 0, MatPinType::Vec2, "uv");
                    const TextureAsset* tx = assets.texture(n.texture.id);
                    const u32 srv = (tx && tx->srv != kInvalidIndex) ? tx->srv : kInvalidIndex;
                    if (srv != kInvalidIndex)
                    {
                        ss << "    float4 " << v0 << "_raw = SampleMaterialTexture(" << srv << "u, " << tx->streamSlot << "u, " << uvExpr << ", dx, dy, 1.0.xxxx);\n";
                        ss << "    float3 " << v0 << " = " << v0 << "_raw.rgb;\n";
                        ss << "    float " << varName(id, 1) << " = " << v0 << "_raw.a;\n";
                    }
                    else
                    {
                        ss << "    float3 " << v0 << " = float3(1.0, 1.0, 1.0);\n";
                        ss << "    float " << varName(id, 1) << " = 1.0;\n";
                    }
                    break;
                }
                case MatNodeKind::Add:
                    ss << "    float3 " << v0 << " = " << readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)")
                       << " + " << readInput(id, 1, MatPinType::Vec3, std::format("float3({0:.6f},{0:.6f},{0:.6f})", n.scalar)) << ";\n";
                    break;
                case MatNodeKind::Subtract:
                    ss << "    float3 " << v0 << " = " << readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)")
                       << " - " << readInput(id, 1, MatPinType::Vec3, std::format("float3({0:.6f},{0:.6f},{0:.6f})", n.scalar)) << ";\n";
                    break;
                case MatNodeKind::Multiply:
                    ss << "    float3 " << v0 << " = " << readInput(id, 0, MatPinType::Vec3, "float3(1,1,1)")
                       << " * " << readInput(id, 1, MatPinType::Vec3, std::format("float3({0:.6f},{0:.6f},{0:.6f})", n.scalar)) << ";\n";
                    break;
                case MatNodeKind::Lerp:
                    ss << "    float3 " << v0 << " = lerp(" << readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)")
                       << ", " << readInput(id, 1, MatPinType::Vec3, "float3(1,1,1)")
                       << ", saturate(" << readInput(id, 2, MatPinType::Float, std::format("{:.6f}", n.scalar)) << "));\n";
                    break;
                case MatNodeKind::Clamp:
                    ss << "    float3 " << v0 << " = saturate(" << readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)") << ");\n";
                    break;
                case MatNodeKind::Sin:
                    ss << "    float3 " << v0 << " = sin(" << readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)") << ") * 0.5 + 0.5;\n";
                    break;
                case MatNodeKind::Power:
                    ss << "    float3 " << v0 << " = pow(max(" << readInput(id, 0, MatPinType::Vec3, "float3(0.5,0.5,0.5)")
                       << ", 1e-4), " << readInput(id, 1, MatPinType::Float, std::format("{:.6f}", (std::max)(n.scalar, 0.01f))) << ");\n";
                    break;
                case MatNodeKind::OneMinus:
                    ss << "    float3 " << v0 << " = 1.0 - " << readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)") << ";\n";
                    break;
                case MatNodeKind::Fresnel:
                    ss << "    float " << v0 << " = pow(saturate(1.0 - saturate(dot(worldNormal, viewDir))), "
                       << readInput(id, 0, MatPinType::Float, std::format("{:.6f}", (std::max)(n.scalar, 0.2f))) << ");\n";
                    break;
                case MatNodeKind::Checker:
                    ss << "    float " << v0 << " = MG_Checker(" << readInput(id, 0, MatPinType::Vec2, "uv")
                       << ", " << readInput(id, 1, MatPinType::Float, std::format("{:.6f}", n.scalar > 0.0f ? n.scalar : 6.0f)) << ");\n";
                    break;
                case MatNodeKind::Noise2D:
                    ss << "    float " << v0 << " = MG_Noise2D(" << readInput(id, 0, MatPinType::Vec2, "uv")
                       << " * " << readInput(id, 1, MatPinType::Float, std::format("{:.6f}", n.scalar > 0.0f ? n.scalar : 4.0f)) << ");\n";
                    break;
                case MatNodeKind::Split:
                {
                    const std::string inV = readInput(id, 0, MatPinType::Vec3, "float3(0,0,0)");
                    ss << "    float3 " << v0 << "_tmp = " << inV << ";\n";
                    ss << "    float " << varName(id, 0) << " = " << v0 << "_tmp.x;\n";
                    ss << "    float " << varName(id, 1) << " = " << v0 << "_tmp.y;\n";
                    ss << "    float " << varName(id, 2) << " = " << v0 << "_tmp.z;\n";
                    break;
                }
                case MatNodeKind::Combine:
                    ss << "    float3 " << v0 << " = float3("
                       << readInput(id, 0, MatPinType::Float, "0.0") << ", "
                       << readInput(id, 1, MatPinType::Float, "0.0") << ", "
                       << readInput(id, 2, MatPinType::Float, "0.0") << ");\n";
                    break;
                case MatNodeKind::PbrOutput:
                    if (incoming.contains(pinKey(id, 0))) ss << "    outBaseColor = max(" << readInput(id, 0, MatPinType::Vec3, "outBaseColor") << ", 0.0);\n";
                    if (incoming.contains(pinKey(id, 1))) ss << "    outMetallic = saturate(" << readInput(id, 1, MatPinType::Float, "outMetallic") << ");\n";
                    if (incoming.contains(pinKey(id, 2))) ss << "    outRoughness = clamp(" << readInput(id, 2, MatPinType::Float, "outRoughness") << ", 0.03, 1.0);\n";
                    if (incoming.contains(pinKey(id, 3))) ss << "    outEmissive = max(" << readInput(id, 3, MatPinType::Vec3, "outEmissive") << ", 0.0);\n";
                    break;
                default:
                    if (!outs.empty()) ss << "    " << hlslType(outs[0].type) << " " << v0 << " = 0.0;\n";
                    break;
            }
        }

        ss << "}\n\n#include \"" << entryInclude << "\"\n";
        outHlsl = ss.str();
        graph.generatedHlsl = outHlsl;
        graph.compileError.clear();
        return true;
    }

    // =================================================================================
    // Preset Material Graphs
    // =================================================================================
    BuiltinMatGraphIds registerBuiltinMaterialGraphs(AssetDatabase& assets)
    {
        BuiltinMatGraphIds ids{};
        auto addNode = [](MaterialGraphAsset& g, u32 id, MatNodeKind k, Vec2 pos, f32 scalar = 1.0f, Vec3 v3 = { 1, 1, 1 }) {
            MatGraphNode n{};
            n.id     = id;
            n.kind   = k;
            n.pos    = pos;
            n.title  = nodeKindName(k);
            n.scalar = scalar;
            n.vec3   = v3;
            g.nodes.push_back(n);
            g.nextId = (std::max)(g.nextId, id + 10);
        };
        auto link = [](MaterialGraphAsset& g, u32 fromN, u32 fromS, u32 toN, u32 toS) {
            g.links.push_back({ g.nextId++, fromN, fromS, toN, toS });
        };

        // 1. Animated Plasma (iridescent moving waves + Fresnel glow)
        {
            MaterialGraphAsset g{};
            g.name = "Animated Plasma";
            addNode(g, 1, MatNodeKind::PbrOutput,     { 620, 140 });
            addNode(g, 2, MatNodeKind::WorldPos,      { 40,  60  });
            addNode(g, 3, MatNodeKind::Time,          { 40,  170 }, 1.8f);
            addNode(g, 4, MatNodeKind::Add,           { 220, 90  }, 0.0f);
            addNode(g, 5, MatNodeKind::Sin,           { 380, 90  });
            addNode(g, 6, MatNodeKind::ConstantVec3,  { 220, 220 }, 1.0f, { 0.08f, 0.25f, 0.95f });
            addNode(g, 7, MatNodeKind::ConstantVec3,  { 220, 320 }, 1.0f, { 1.0f, 0.20f, 0.72f });
            addNode(g, 8, MatNodeKind::Lerp,          { 440, 230 }, 0.5f);
            addNode(g, 9, MatNodeKind::Fresnel,       { 240, 420 }, 2.6f);
            addNode(g, 10, MatNodeKind::Multiply,     { 450, 380 }, 2.4f);
            addNode(g, 11, MatNodeKind::ConstantFloat,{ 440, 10  }, 0.18f);
            link(g, 2, 0, 4, 0); link(g, 3, 0, 4, 1);
            link(g, 4, 0, 5, 0);
            link(g, 6, 0, 8, 0); link(g, 7, 0, 8, 1); link(g, 5, 0, 8, 2);
            link(g, 8, 0, 1, 0);  // BaseColor
            link(g, 11, 0, 1, 2); // Roughness
            link(g, 8, 0, 10, 0); link(g, 9, 0, 10, 1);
            link(g, 10, 0, 1, 3); // Emissive
            ids.plasmaGraph = assets.addMaterialGraph("builtin://matgraph/plasma", std::move(g));

            MaterialAsset m{};
            m.name = "Graph: Plasma";
            m.baseColor = { 0.4f, 0.3f, 1.0f };
            m.roughness = 0.2f;
            m.metallic  = 0.35f;
            m.materialGraph.id = ids.plasmaGraph;
            ids.plasmaMat = assets.addMaterial("builtin://material/Graph: Plasma", std::move(m));
        }

        // 2. Fresnel Hologram (cyan rim + pulsing emissive)
        {
            MaterialGraphAsset g{};
            g.name = "Fresnel Hologram";
            addNode(g, 1, MatNodeKind::PbrOutput,     { 620, 140 });
            addNode(g, 2, MatNodeKind::ConstantVec3,  { 60,  60  }, 1.0f, { 0.04f, 0.14f, 0.24f });
            addNode(g, 3, MatNodeKind::ConstantVec3,  { 60,  180 }, 1.0f, { 0.15f, 0.92f, 1.0f });
            addNode(g, 4, MatNodeKind::Fresnel,       { 60,  300 }, 2.2f);
            addNode(g, 5, MatNodeKind::Multiply,      { 280, 220 }, 3.5f);
            addNode(g, 6, MatNodeKind::Multiply,      { 440, 260 }, 3.0f);
            addNode(g, 7, MatNodeKind::ConstantFloat, { 420, 60  }, 0.12f);
            addNode(g, 8, MatNodeKind::ConstantFloat, { 420, 130 }, 0.85f);
            link(g, 2, 0, 1, 0);
            link(g, 8, 0, 1, 1);
            link(g, 7, 0, 1, 2);
            link(g, 3, 0, 5, 0); link(g, 4, 0, 5, 1);
            link(g, 5, 0, 6, 0);
            link(g, 6, 0, 1, 3);
            ids.hologramGraph = assets.addMaterialGraph("builtin://matgraph/hologram", std::move(g));

            MaterialAsset m{};
            m.name = "Graph: Hologram";
            m.baseColor = { 0.05f, 0.2f, 0.35f };
            m.roughness = 0.12f;
            m.metallic  = 0.85f;
            m.materialGraph.id = ids.hologramGraph;
            ids.hologramMat = assets.addMaterial("builtin://material/Graph: Hologram", std::move(m));
        }

        // 3. Procedural Marble
        {
            MaterialGraphAsset g{};
            g.name = "Procedural Marble";
            addNode(g, 1, MatNodeKind::PbrOutput,     { 620, 140 });
            addNode(g, 2, MatNodeKind::TexCoord,      { 40,  80  });
            addNode(g, 3, MatNodeKind::Noise2D,       { 220, 80  }, 8.0f);
            addNode(g, 4, MatNodeKind::ConstantVec3,  { 200, 210 }, 1.0f, { 0.88f, 0.86f, 0.82f });
            addNode(g, 5, MatNodeKind::ConstantVec3,  { 200, 310 }, 1.0f, { 0.16f, 0.20f, 0.24f });
            addNode(g, 6, MatNodeKind::Lerp,          { 420, 180 }, 0.5f);
            addNode(g, 7, MatNodeKind::ConstantFloat, { 420, 60  }, 0.15f);
            link(g, 2, 0, 3, 0);
            link(g, 4, 0, 6, 0); link(g, 5, 0, 6, 1); link(g, 3, 0, 6, 2);
            link(g, 6, 0, 1, 0);
            link(g, 7, 0, 1, 2);
            ids.marbleGraph = assets.addMaterialGraph("builtin://matgraph/marble", std::move(g));

            MaterialAsset m{};
            m.name = "Graph: Marble";
            m.baseColor = { 0.85f, 0.84f, 0.80f };
            m.roughness = 0.15f;
            m.metallic  = 0.0f;
            m.materialGraph.id = ids.marbleGraph;
            ids.marbleMat = assets.addMaterial("builtin://material/Graph: Marble", std::move(m));
        }

        // 4. Checker Glow
        {
            MaterialGraphAsset g{};
            g.name = "Checker Glow";
            addNode(g, 1, MatNodeKind::PbrOutput,     { 620, 140 });
            addNode(g, 2, MatNodeKind::TexCoord,      { 40,  80  });
            addNode(g, 3, MatNodeKind::Checker,       { 220, 80  }, 8.0f);
            addNode(g, 4, MatNodeKind::ConstantVec3,  { 200, 210 }, 1.0f, { 0.10f, 0.11f, 0.14f });
            addNode(g, 5, MatNodeKind::ConstantVec3,  { 200, 310 }, 1.0f, { 0.95f, 0.72f, 0.22f });
            addNode(g, 6, MatNodeKind::Lerp,          { 420, 160 }, 0.5f);
            addNode(g, 7, MatNodeKind::Multiply,      { 420, 300 }, 1.2f);
            link(g, 2, 0, 3, 0);
            link(g, 4, 0, 6, 0); link(g, 5, 0, 6, 1); link(g, 3, 0, 6, 2);
            link(g, 6, 0, 1, 0);
            link(g, 5, 0, 7, 0); link(g, 3, 0, 7, 1);
            link(g, 7, 0, 1, 3);
            ids.checkerGraph = assets.addMaterialGraph("builtin://matgraph/checker_glow", std::move(g));

            MaterialAsset m{};
            m.name = "Graph: Checker Glow";
            m.baseColor = { 0.5f, 0.45f, 0.2f };
            m.roughness = 0.25f;
            m.metallic  = 0.5f;
            m.materialGraph.id = ids.checkerGraph;
            ids.checkerMat = assets.addMaterial("builtin://material/Graph: Checker Glow", std::move(m));
        }

        return ids;
    }

    // =================================================================================
    // JSON Serialization
    // =================================================================================
    JsonValue serializeMaterialGraphs(const AssetDatabase& assets)
    {
        JsonValue::Array arr;
        for (u64 id : assets.materialGraphs())
        {
            const MaterialGraphAsset* g = assets.materialGraph(id);
            if (!g) continue;
            JsonValue::Object obj;
            obj["path"]   = JsonValue(g->path);
            obj["name"]   = JsonValue(g->name);
            obj["nextId"] = JsonValue(static_cast<f64>(g->nextId));

            JsonValue::Array nodes;
            for (const MatGraphNode& n : g->nodes)
            {
                JsonValue::Object no;
                no["id"]     = JsonValue(static_cast<f64>(n.id));
                no["kind"]   = JsonValue(static_cast<f64>(static_cast<u8>(n.kind)));
                no["pos"]    = JsonValue(JsonValue::Array{ JsonValue(n.pos.x), JsonValue(n.pos.y) });
                no["title"]  = JsonValue(n.title);
                no["scalar"] = JsonValue(n.scalar);
                no["vec3"]   = JsonValue(JsonValue::Array{ JsonValue(n.vec3.x), JsonValue(n.vec3.y), JsonValue(n.vec3.z) });
                if (n.texture.id) no["texture"] = JsonValue(assets.pathOf(n.texture.id));
                nodes.push_back(JsonValue(std::move(no)));
            }
            obj["nodes"] = JsonValue(std::move(nodes));

            JsonValue::Array links;
            for (const MatGraphLink& l : g->links)
            {
                JsonValue::Object lo;
                lo["id"]       = JsonValue(static_cast<f64>(l.id));
                lo["fromNode"] = JsonValue(static_cast<f64>(l.fromNode));
                lo["fromSlot"] = JsonValue(static_cast<f64>(l.fromSlot));
                lo["toNode"]   = JsonValue(static_cast<f64>(l.toNode));
                lo["toSlot"]   = JsonValue(static_cast<f64>(l.toSlot));
                links.push_back(JsonValue(std::move(lo)));
            }
            obj["links"] = JsonValue(std::move(links));
            arr.push_back(JsonValue(std::move(obj)));
        }
        return JsonValue(std::move(arr));
    }

    void deserializeMaterialGraphs(AssetDatabase& assets, const JsonValue& arr)
    {
        if (!arr.isArray()) return;
        for (const JsonValue& item : arr.asArray())
        {
            if (!item.isObject()) continue;
            const std::string& path = item["path"].asString();
            if (path.empty()) continue;
            MaterialGraphAsset g{};
            g.name   = item["name"].asString();
            g.nextId = item["nextId"].asUint(100);
            if (item["nodes"].isArray())
            {
                for (const JsonValue& no : item["nodes"].asArray())
                {
                    MatGraphNode n{};
                    n.id     = no["id"].asUint();
                    n.kind   = static_cast<MatNodeKind>(no["kind"].asUint());
                    if (no["pos"].isArray() && no["pos"].asArray().size() >= 2)
                        n.pos = { no["pos"].asArray()[0].asFloat(), no["pos"].asArray()[1].asFloat() };
                    n.title  = no["title"].asString();
                    n.scalar = no["scalar"].asFloat(0.5f);
                    if (no["vec3"].isArray() && no["vec3"].asArray().size() >= 3)
                        n.vec3 = { no["vec3"].asArray()[0].asFloat(1.0f), no["vec3"].asArray()[1].asFloat(1.0f), no["vec3"].asArray()[2].asFloat(1.0f) };
                    if (no["texture"].isString()) n.texture.id = assets.resolve(no["texture"].asString(), reflect::AssetKind::Texture);
                    g.nodes.push_back(std::move(n));
                }
            }
            if (item["links"].isArray())
            {
                for (const JsonValue& lo : item["links"].asArray())
                {
                    g.links.push_back({ lo["id"].asUint(), lo["fromNode"].asUint(), lo["fromSlot"].asUint(), lo["toNode"].asUint(), lo["toSlot"].asUint() });
                }
            }
            g.dirty = true;
            ++g.revision;
            (void)assets.addMaterialGraph(path, std::move(g));
        }
    }
}

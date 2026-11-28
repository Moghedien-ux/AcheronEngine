#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/Core/Logger.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace acheron
{
    namespace
    {
        struct ObjKey
        {
            i32 v{ -1 }, vt{ -1 }, vn{ -1 };
            bool operator==(const ObjKey&) const = default;
        };

        struct ObjKeyHash
        {
            usize operator()(const ObjKey& k) const noexcept
            {
                usize h = std::hash<i32>{}(k.v);
                h ^= std::hash<i32>{}(k.vt) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<i32>{}(k.vn) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };

        i32 resolveObjIndex(i32 raw, usize count) noexcept
        {
            if (raw > 0) return raw - 1;
            if (raw < 0) return static_cast<i32>(count) + raw;
            return -1;
        }
    }

    Result<std::unique_ptr<Mesh>> ObjLoader::loadFromFile(const std::string& filePath)
    {
        std::ifstream f(filePath);
        if (!f.is_open())
        {
            return std::unexpected("Cannot open OBJ file: " + filePath);
        }
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string stem = std::filesystem::path(filePath).stem().string();
        return loadFromString(ss.str(), stem.empty() ? "ImportedMesh" : stem);
    }

    Result<std::unique_ptr<Mesh>> ObjLoader::loadFromString(const std::string& objSource, const std::string& meshName)
    {
        std::vector<Vec3> positions;
        std::vector<Vec2> uvs;
        std::vector<Vec3> normals;

        std::vector<Vertex> vertices;
        std::vector<u32> indices;
        std::unordered_map<ObjKey, u32, ObjKeyHash> cache;

        std::istringstream stream(objSource);
        std::string line;
        while (std::getline(stream, line))
        {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ls(line);
            std::string tag;
            ls >> tag;

            if (tag == "v")
            {
                Vec3 p{};
                if (ls >> p.x >> p.y >> p.z) positions.push_back(p);
            }
            else if (tag == "vt")
            {
                Vec2 uv{};
                if (ls >> uv.x >> uv.y) uvs.push_back({ uv.x, 1.0f - uv.y });
            }
            else if (tag == "vn")
            {
                Vec3 n{};
                if (ls >> n.x >> n.y >> n.z) normals.push_back(n.normalized());
            }
            else if (tag == "f")
            {
                std::vector<ObjKey> face;
                std::string tok;
                while (ls >> tok)
                {
                    ObjKey k{};
                    const usize s1 = tok.find('/');
                    if (s1 == std::string::npos)
                    {
                        k.v = resolveObjIndex(std::stoi(tok), positions.size());
                    }
                    else
                    {
                        k.v = resolveObjIndex(std::stoi(tok.substr(0, s1)), positions.size());
                        const usize s2 = tok.find('/', s1 + 1);
                        if (s2 == std::string::npos)
                        {
                            if (s1 + 1 < tok.size())
                                k.vt = resolveObjIndex(std::stoi(tok.substr(s1 + 1)), uvs.size());
                        }
                        else
                        {
                            if (s2 > s1 + 1)
                                k.vt = resolveObjIndex(std::stoi(tok.substr(s1 + 1, s2 - s1 - 1)), uvs.size());
                            if (s2 + 1 < tok.size())
                                k.vn = resolveObjIndex(std::stoi(tok.substr(s2 + 1)), normals.size());
                        }
                    }
                    face.push_back(k);
                }

                // Triangulate polygon fan; flip winding (0, i+1, i) from RH CCW OBJ convention to LH CW
                for (usize i = 1; i + 1 < face.size(); ++i)
                {
                    const ObjKey tri[3] = { face[0], face[i + 1], face[i] };
                    for (const auto& k : tri)
                    {
                        auto it = cache.find(k);
                        if (it != cache.end())
                        {
                            indices.push_back(it->second);
                        }
                        else
                        {
                            Vertex v{};
                            if (k.v >= 0 && k.v < static_cast<i32>(positions.size()))
                                v.position = positions[static_cast<usize>(k.v)];
                            if (k.vt >= 0 && k.vt < static_cast<i32>(uvs.size()))
                                v.texCoord = uvs[static_cast<usize>(k.vt)];
                            if (k.vn >= 0 && k.vn < static_cast<i32>(normals.size()))
                                v.normal = normals[static_cast<usize>(k.vn)];

                            const u32 newIdx = static_cast<u32>(vertices.size());
                            vertices.push_back(v);
                            cache.emplace(k, newIdx);
                            indices.push_back(newIdx);
                        }
                    }
                }
            }
        }

        if (vertices.empty() || indices.empty())
        {
            return std::unexpected("OBJ contained no valid geometry: " + meshName);
        }

        auto mesh = std::make_unique<Mesh>(meshName);
        mesh->setGeometry(std::move(vertices), std::move(indices));
        if (normals.empty()) mesh->calculateNormals();
        mesh->calculateTangents();

        ACH_LOG_INFO("Assets", "Loaded OBJ '{}' ({} verts, {} tris).",
            meshName, mesh->vertexCount(), mesh->indexCount() / 3);
        return mesh;
    }
}

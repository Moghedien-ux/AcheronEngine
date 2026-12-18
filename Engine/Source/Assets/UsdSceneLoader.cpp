#include <Acheron/Assets/UsdSceneLoader.h>

#include <fstream>
#include <sstream>

namespace acheron
{
    bool UsdSceneLoader::loadFromMemory(std::string_view text, UsdScene& out, std::string& error)
    {
        out.meshes.clear();
        size_t pos = 0;
        while (true)
        {
            const size_t p = text.find("def Mesh", pos);
            if (p == std::string_view::npos) break;

            const size_t q1 = text.find('"', p);
            if (q1 == std::string_view::npos) { error = "USD: malformed def Mesh (no name)"; return false; }
            const size_t q2 = text.find('"', q1 + 1);
            if (q2 == std::string_view::npos) { error = "USD: unterminated mesh name"; return false; }
            const std::string name(text.substr(q1 + 1, q2 - q1 - 1));

            const size_t next = text.find("def Mesh", q2);
            const size_t end = (next == std::string_view::npos) ? text.size() : next;
            const std::string_view block = text.substr(p, end - p);

            UsdMeshData d;
            std::string meshErr;
            if (!UsdMeshLoader::loadFromMemory(block, d, meshErr))
            {
                error = "USD mesh '" + name + "': " + meshErr;
                return false;
            }
            out.meshes.push_back(UsdSceneMesh{ name, std::move(d) });
            pos = end;
        }

        if (out.meshes.empty())
        {
            error = "USD: no 'def Mesh' prims found";
            return false;
        }
        return true;
    }

    bool UsdSceneLoader::loadFromFile(const std::string& path, UsdScene& out, std::string& error)
    {
        std::ifstream f(path);
        if (!f)
        {
            error = "USD: cannot open file: " + path;
            return false;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        return loadFromMemory(ss.str(), out, error);
    }
}
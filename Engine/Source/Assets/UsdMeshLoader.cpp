#include <Acheron/Assets/UsdMeshLoader.h>

#include <fstream>
#include <sstream>

namespace acheron
{
    namespace
    {
        bool extractArray(std::string_view t, std::string_view key, std::string& out)
        {
            const size_t p = t.find(key);
            if (p == std::string_view::npos) return false;
            const size_t b = t.find('[', p);
            if (b == std::string_view::npos) return false;
            const size_t e = t.find(']', b);
            if (e == std::string_view::npos) return false;
            out = std::string(t.substr(b + 1, e - b - 1));
            return true;
        }

        std::vector<f32> parseFloats(const std::string& s)
        {
            std::vector<f32> v;
            std::string cur;
            auto flush = [&]() { if (!cur.empty()) { v.push_back(std::stof(cur)); cur.clear(); } };
            for (char c : s)
            {
                if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
                    cur += c;
                else
                    flush();
            }
            flush();
            return v;
        }
    }

    bool UsdMeshLoader::loadFromMemory(std::string_view text, UsdMeshData& out, std::string& error)
    {
        std::string pts;
        if (!extractArray(text, "points", pts))
        {
            error = "USD: missing 'points' array";
            return false;
        }

        UsdMeshData d;
        const std::vector<f32> pf = parseFloats(pts);
        d.points.reserve(pf.size() / 3);
        for (size_t i = 0; i + 2 < pf.size(); i += 3)
            d.points.emplace_back(pf[i], pf[i + 1], pf[i + 2]);

        std::string idx;
        if (extractArray(text, "faceVertexIndices", idx))
        {
            for (f32 f : parseFloats(idx)) d.faceVertexIndices.push_back(static_cast<u32>(f));
        }

        std::string cnt;
        if (extractArray(text, "faceVertexCounts", cnt))
        {
            for (f32 f : parseFloats(cnt)) d.faceVertexCounts.push_back(static_cast<u32>(f));
        }

        out = std::move(d);
        return true;
    }

    bool UsdMeshLoader::loadFromFile(const std::string& path, UsdMeshData& out, std::string& error)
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
#include <Acheron/Content/GamePackager.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Windows.h>
#include <filesystem>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace acheron::content
{
    namespace fs = std::filesystem;

    namespace
    {
        fs::path currentExeDir()
        {
            wchar_t buf[MAX_PATH]{};
            GetModuleFileNameW(nullptr, buf, MAX_PATH);
            return fs::path(buf).parent_path();
        }

        void copyDirRecursive(const fs::path& src, const fs::path& dst, u64& copiedBytes)
        {
            std::error_code ec;
            if (!fs::is_directory(src, ec)) return;
            fs::create_directories(dst, ec);
            for (const auto& entry : fs::recursive_directory_iterator(src, ec))
            {
                const fs::path rel = fs::relative(entry.path(), src, ec);
                const fs::path out = dst / rel;
                if (entry.is_directory())
                {
                    fs::create_directories(out, ec);
                }
                else if (entry.is_regular_file())
                {
                    fs::create_directories(out.parent_path(), ec);
                    fs::copy_file(entry.path(), out, fs::copy_options::overwrite_existing, ec);
                    if (!ec) copiedBytes += fs::file_size(out, ec);
                }
            }
        }
    }

    namespace
    {
        bool sameFile(const fs::path& a, const fs::path& b)
        {
            std::error_code ec;
            const u64 size = fs::file_size(a, ec);
            if (ec || fs::file_size(b, ec) != size || ec) return false;
            std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
            std::vector<char> p(1u << 20), q(1u << 20);
            for (u64 at = 0; at < size;)
            {
                const auto n = static_cast<std::streamsize>((std::min<u64>)(p.size(), size - at));
                if (!x.read(p.data(), n) || !y.read(q.data(), n) || std::memcmp(p.data(), q.data(), static_cast<usize>(n)) != 0) return false;
                at += static_cast<u64>(n);
            }
            return true;
        }
        std::string fileNameOf(const std::string& name)
        {
            std::string out;
            for (const char c : name) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' ? c : '_';
            return out.empty() ? "AddOn" : out;
        }
    }

    PackageResult packageStandaloneGame(const world::Scene& scene, AssetDatabase& assets, const PackageOptions& options)
    {
        PackageResult res{};
        if (options.outputDir.empty())
        {
            res.error = "Output directory is empty.";
            return res;
        }

        std::error_code ec;
        const fs::path outRoot(options.outputDir);
        fs::create_directories(outRoot / "Data", ec);
        if (ec)
        {
            res.error = std::format("Failed to create output directory '{}': {}", options.outputDir, ec.message());
            return res;
        }

        // T26.14: a part is what a whole package of today has and the one that was given out has not
        const bool part = !options.partFor.empty();
        const fs::path given = fs::path(options.partFor);
        if (part && (!fs::is_regular_file(given / "Data" / "game.achpak", ec) || fs::equivalent(given, outRoot, ec)))
        {
            res.error = std::format("'{}' is not the folder of a packaged game, or the one to write to.", options.partFor);
            return res;
        }

        // 1. Cook all scene & project assets into Data/game.achpak
        const fs::path pakPath = outRoot / "Data" / (part ? "today.tmp" : "game.achpak");
        CookOptions cook{};
        cook.pakTextures = options.pakTextures;
        cook.compress    = options.compress && !part;
        cook.clusterHierarchies = options.clusterHierarchies;
        cook.clusterStreaming   = options.clusterStreaming;
        cook.levels     = options.levels;  // T21.7
        cook.startLevel = options.startLevel;
        cook.project    = options.project;
        if (const auto p = JsonValue::parse(options.project)) cook.game = (*p)["name"].asString();
        if (!PakWriter::cookProject(scene, assets, pakPath.string(), res.cookStats, res.error, cook)) return res;
        res.pakPath = pakPath.string();
        res.totalBytes += res.cookStats.totalPakBytes;

        if (part)
        {
            PackageInfo info;
            info.kind = options.addOn ? PackageKind::AddOn : PackageKind::Patch;
            info.name = options.addOn ? options.partName : std::string();
            info.game = cook.game;
            if (!options.addOn)  // one more than the last
                for (const fs::path& dir : { given / "Data", outRoot / "Data" })
                    for (const auto& f : fs::directory_iterator(dir, ec))
                        if (f.path().extension() == ".achpatch") { PakReader r; std::string why; if (r.open(f.path().string(), why)) info.version = (std::max)(info.version, r.info().version); }
            ++info.version;
            const fs::path to = options.addOn ? outRoot / "AddOns" / (fileNameOf(options.partName) + ".achaddon") : outRoot / "Data" / std::format("Patch{}.achpatch", info.version);
            fs::create_directories(to.parent_path(), ec);
            const bool ok = writePart((given / "Data" / "game.achpak").string(), pakPath.string(), to.string(), info, assets.device().jobSystem(), options.compress, res.part, res.error);
            fs::remove(pakPath, ec);
            if (!ok) return res;
            res.pakPath    = to.string();
            res.totalBytes = res.part.bytes;
        }
        else
        // 2. Write game.json manifest
        {
            JsonValue::Object manifest;
            manifest["title"]      = JsonValue(options.gameName);
            manifest["pak"]        = JsonValue(std::string("Data/game.achpak"));
            manifest["width"]      = JsonValue(static_cast<f64>(options.windowWidth));
            manifest["height"]     = JsonValue(static_cast<f64>(options.windowHeight));
            manifest["fullscreen"] = JsonValue(options.fullscreen);
            const std::string text = json::write(JsonValue(std::move(manifest)), true);
            const fs::path manifestPath = outRoot / "game.json";
            std::ofstream mf(manifestPath, std::ios::binary | std::ios::trunc);
            if (!mf) { res.error = "Failed to write game.json"; return res; }
            mf.write(text.data(), static_cast<std::streamsize>(text.size()));
            res.totalBytes += text.size();
        }

        // 3. Copy AcheronPlayer.exe -> <outputDir>/<gameName>.exe
        const fs::path exeDir = currentExeDir();
        if (!part)
        {
        const fs::path playerSrc = exeDir / "AcheronPlayer.exe";
        if (!fs::is_regular_file(playerSrc, ec))
        {
            res.error = std::format("Standalone player binary '{}' not found next to editor.", playerSrc.string());
            return res;
        }
        const fs::path playerDst = outRoot / (options.gameName + ".exe");
        fs::copy_file(playerSrc, playerDst, fs::copy_options::overwrite_existing, ec);
        if (ec) { res.error = std::format("Failed to copy player executable: {}", ec.message()); return res; }
        res.executablePath = playerDst.string();
        res.totalBytes += fs::file_size(playerDst, ec);

        // T21.3: the game's own C++ classes
        if (const fs::path module = exeDir / "GameModule.dll"; fs::exists(module, ec))
        {
            fs::copy_file(module, outRoot / "GameModule.dll", fs::copy_options::overwrite_existing, ec);
            if (ec) ACH_LOG_WARN("Packager", "GameModule.dll was not copied: {}", ec.message());
        }

        // 4. Stage Shaders/, DXC DLLs, and optional Agility SDK D3D12/ runtime
        copyDirRecursive(exeDir / "Shaders", outRoot / "Shaders", res.totalBytes);
        // T6.4: ship the editor's PSO desc database (GfxDeviceDesc default path, CWD-relative) so the
        // game warms up every pipeline the editor has seen; the game reads it from <exe>/ShaderCache/.
        // T18.3: and the compiled shaders with it.
        if (options.pipelines)
        {
            u32 missing = 0;
            const u64 bytes = options.pipelines->exportTo((outRoot / "ShaderCache").string(), missing);
            res.totalBytes += bytes;
            ACH_LOG_INFO("Packager", "Compiled shaders: {:.1f} MiB{}.", bytes / 1048576.0, missing ? std::format(", {} left for the first start", missing) : "");
        }
        else if (const fs::path psoDb = "ShaderCache/pso_cache.bin"; fs::is_regular_file(psoDb, ec))
        {
            fs::create_directories(outRoot / "ShaderCache", ec);
            fs::copy_file(psoDb, outRoot / "ShaderCache" / "pso_cache.bin", fs::copy_options::overwrite_existing, ec);
            if (!ec) res.totalBytes += fs::file_size(psoDb, ec);
        }
        for (const char* dll : { "dxcompiler.dll", "dxil.dll", "dstorage.dll", "dstoragecore.dll" })
        {
            const fs::path srcDll = exeDir / dll;
            if (fs::is_regular_file(srcDll, ec))
            {
                const fs::path dstDll = outRoot / dll;
                fs::copy_file(srcDll, dstDll, fs::copy_options::overwrite_existing, ec);
                if (!ec) res.totalBytes += fs::file_size(dstDll, ec);
            }
        }
        if (fs::is_directory(exeDir / "D3D12", ec))
        {
            copyDirRecursive(exeDir / "D3D12", outRoot / "D3D12", res.totalBytes);
        }

        }

        // 5. T11.1: the tiles of large terrains, sculpted ones included
        res.totalBytes += world::packageTerrains(scene, outRoot, res.error);
        for (const CookOptions::Level& l : options.levels) if (res.error.empty()) res.totalBytes += world::packageTerrains(*l.scene, outRoot, res.error);
        if (!res.error.empty()) return res;

        // 6. T26.9: films lie beside the pak, with the lines that are said in them
        for (const std::string& film : res.cookStats.films)
        {
            const fs::path from = fs::path(assets.contentRoot()) / film;
            if (!fs::is_regular_file(from, ec)) { ACH_LOG_WARN("Packager", "The film '{}' is missing.", film); continue; }
            const auto take = [&](const fs::path& file, const std::string& as) {
                const fs::path to = outRoot / fs::path(as);
                fs::create_directories(to.parent_path(), ec);
                fs::copy_file(file, to, fs::copy_options::overwrite_existing, ec);
                if (ec) { ACH_LOG_WARN("Packager", "'{}' cannot be written: {}", as, ec.message()); return; }
                res.totalBytes += fs::file_size(to, ec);
            };
            take(from, film);
            const std::string stem = from.stem().string() + ".";
            for (const auto& beside : fs::directory_iterator(from.parent_path(), ec))
                if (beside.path().extension() == ".srt" && beside.path().filename().string().starts_with(stem))
                    take(beside.path(), (fs::path(film).parent_path() / beside.path().filename()).generic_string());
        }

        if (part)
        {
            // Of the loose files only those the game does not have like this.
            for (const char* dir : { "Terrain", "Content" })
            {
                std::vector<fs::path> known;
                for (const auto& f : fs::recursive_directory_iterator(outRoot / dir, ec))
                    if (f.is_regular_file() && sameFile(f.path(), given / fs::relative(f.path(), outRoot, ec))) known.push_back(f.path());
                for (const fs::path& f : known) { res.totalBytes -= (std::min<u64>)(fs::file_size(f, ec), res.totalBytes); fs::remove(f, ec); }
                if (fs::is_directory(outRoot / dir, ec) && fs::is_empty(outRoot / dir, ec)) fs::remove(outRoot / dir, ec);
            }
            if (fs::is_empty(outRoot / "Data", ec)) fs::remove(outRoot / "Data", ec);
            for (const std::string& l : res.part.left) ACH_LOG_WARN("Packager", "'{}' is a thing of the game itself and was changed: an add-on cannot bring that, a patch can.", l);
            res.ok = true;
            ACH_LOG_INFO("Packager", "{} '{}': {} new, {} changed, {} removed, {} the same; {:.2f} MiB in all.", options.addOn ? "Add-on" : "Patch", res.pakPath, res.part.added, res.part.changed, res.part.removed, res.part.same, res.totalBytes / 1048576.0);
            return res;
        }
        res.ok = true;
        ACH_LOG_INFO("Packager", "Packaged standalone game '{}' -> '{}' ({:.2f} MiB total).",
            options.gameName, outRoot.string(), res.totalBytes / 1048576.0);
        return res;
    }
}

#pragma once

#include <Acheron/Gfx/GfxCommon.h>
#include <filesystem>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace acheron::gfx
{
    struct ShaderDesc
    {
        std::string file;                 // relative to a shader directory (e.g. "Gfx/GpuCulling.hlsl"), or virtual name when `source` is set
        std::string entry{ "main" };
        std::string profile;              // "vs_6_6", "ps_6_6", "cs_6_6", "ms_6_6", "as_6_6"
        std::vector<std::string> defines; // "NAME" or "NAME=VALUE"
        std::string source;               // optional in-memory HLSL source (used for generated material graphs)

        [[nodiscard]] bool isValid() const noexcept { return (!file.empty() || !source.empty()) && !profile.empty(); }
        [[nodiscard]] u64 hash() const noexcept;
    };

    struct CompiledShader
    {
        std::vector<u8> bytecode;
        u64 bytecodeHash{ 0 };
        std::vector<std::string> dependencies;  // absolute paths: main file + every include

        [[nodiscard]] D3D12_SHADER_BYTECODE view() const noexcept { return { bytecode.data(), bytecode.size() }; }
    };

    // ---------------------------------------------------------------------------------
    // ShaderCompiler — DXC front-end with a content-addressed disk cache & hot reload.
    //
    //  * dxcompiler.dll is loaded at runtime (no import lib needed, newest DLL wins).
    //  * Thread-safe: each thread lazily gets its own IDxcCompiler3 instance, so the
    //    pipeline cache can compile shaders in parallel on job threads.
    //  * Cache key = (file, entry, profile, defines, flags). An entry stores the hash of
    //    every file it included; it is reused only if all of those files are unchanged.
    //  * pollChangedFiles() reports edited source files so pipelines can be rebuilt live.
    // ---------------------------------------------------------------------------------
    class ShaderCompiler : NonCopyable
    {
    public:
        ShaderCompiler(std::vector<std::string> shaderDirectories, std::string cacheDirectory, bool debugInfo);
        ~ShaderCompiler();

        [[nodiscard]] bool isAvailable() const noexcept { return m_createInstance != nullptr; }

        [[nodiscard]] Result<std::shared_ptr<const CompiledShader>> compile(const ShaderDesc& desc);

        // T18.3: copies the compiled shader into another cache directory (a packaged game). False if it is not in the cache.
        bool exportCompiled(const ShaderDesc& desc, const std::filesystem::path& directory);

        // Returns absolute paths of tracked shader sources modified since the last call.
        [[nodiscard]] std::vector<std::string> pollChangedFiles();

        [[nodiscard]] const std::vector<std::filesystem::path>& directories() const noexcept { return m_dirs; }

    private:
        struct ThreadCompiler;
        [[nodiscard]] ThreadCompiler& threadCompiler();
        [[nodiscard]] std::filesystem::path resolve(const std::string& file) const;
        [[nodiscard]] std::shared_ptr<const CompiledShader> loadFromCache(u64 key);
        void storeToCache(u64 key, const CompiledShader& shader);
        [[nodiscard]] u64 cacheKey(const ShaderDesc& desc) const noexcept;
        [[nodiscard]] Result<std::shared_ptr<const CompiledShader>> compileSource(const ShaderDesc& desc, u64 key);
        [[nodiscard]] std::optional<u64> contentHash(const std::string& path);
        // Files below a shader directory are stored relative to it, so a cache can move to another folder.
        [[nodiscard]] std::string portablePath(const std::string& path) const;
        [[nodiscard]] std::string localPath(const std::string& portable) const;
        void trackDependencies(const CompiledShader& shader);

        std::vector<std::filesystem::path> m_dirs;
        std::filesystem::path m_cacheDir;
        bool m_debugInfo{ false };
        HMODULE m_dxcModule{ nullptr };
        void* m_createInstance{ nullptr };  // DxcCreateInstanceProc

        std::mutex m_mutex;
        std::unordered_map<std::string, std::filesystem::file_time_type> m_tracked;

        // T18.3: every shader depends on the same dozen files; read each of them once, not once per shader.
        struct FileHash
        {
            std::filesystem::file_time_type time;
            u64 hash{ 0 };
        };
        std::mutex m_hashMutex;
        std::unordered_map<std::string, FileHash> m_fileHashes;
        // Shaders being compiled right now: whoever wants one of them waits for it instead of compiling it again.
        std::mutex m_compilingMutex;
        std::condition_variable m_compiled;
        std::unordered_set<u64> m_compiling;
    };
}

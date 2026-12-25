#include <Acheron/Gfx/ShaderCompiler.h>
#include <Acheron/Core/Profiler.h>
#include <dxcapi.h>
#include <atomic>
#include <cstring>
#include <fstream>
#include <optional>

namespace acheron::gfx
{
    namespace fs = std::filesystem;

    namespace
    {
        constexpr u32 kCacheMagic   = 0x43534341;  // "ACSC"
        constexpr u32 kCacheVersion = 4;  // 4: portable dependency paths (T18.3)

        std::wstring widen(std::string_view s)
        {
            if (s.empty()) return {};
            const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring w(static_cast<usize>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), len);
            return w;
        }

        std::optional<std::vector<u8>> readFile(const fs::path& p)
        {
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) return std::nullopt;
            const auto size = static_cast<usize>(f.tellg());
            std::vector<u8> data(size);
            f.seekg(0);
            if (size > 0 && !f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size))) return std::nullopt;
            return data;
        }

        std::optional<u64> hashFile(const fs::path& p)
        {
            auto data = readFile(p);
            if (!data) return std::nullopt;
            return hashBytes(data->data(), data->size());
        }

        std::string normalized(const fs::path& p)
        {
            std::error_code ec;
            fs::path c = fs::weakly_canonical(p, ec);
            fs::path out = ec ? p : c;
            return out.make_preferred().string();
        }

        // Minor shader model from "xs_6_6" -> 6.
        u32 profileMinor(std::string_view profile)
        {
            const auto pos = profile.rfind('_');
            if (pos == std::string_view::npos || pos + 1 >= profile.size()) return 0;
            return static_cast<u32>(profile[pos + 1] - '0');
        }

        // Records every file DXC pulls in so the cache and hot reload know the full dependency set.
        class IncludeHandler final : public IDxcIncludeHandler
        {
        public:
            IncludeHandler(IDxcUtils* utils, const std::vector<fs::path>& dirs, std::vector<std::string>& deps)
                : m_utils(utils), m_dirs(dirs), m_deps(deps) {}
            virtual ~IncludeHandler() = default;

            HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR fileName, IDxcBlob** includeSource) override
            {
                if (!includeSource) return E_INVALIDARG;
                *includeSource = nullptr;

                fs::path requested(fileName);
                std::vector<fs::path> candidates{ requested };
                std::wstring trimmed = requested.wstring();
                while (trimmed.starts_with(L"./") || trimmed.starts_with(L".\\")) trimmed.erase(0, 2);
                for (const auto& d : m_dirs) candidates.push_back(d / trimmed);

                for (const auto& c : candidates)
                {
                    std::error_code ec;
                    if (!fs::is_regular_file(c, ec)) continue;
                    ComPtr<IDxcBlobEncoding> blob;
                    if (FAILED(m_utils->LoadFile(c.c_str(), nullptr, &blob))) continue;
                    m_deps.push_back(normalized(c));
                    *includeSource = blob.Detach();
                    return S_OK;
                }
                return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            }

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
            {
                if (!object) return E_POINTER;
                if (riid == __uuidof(IDxcIncludeHandler) || riid == __uuidof(IUnknown))
                {
                    *object = static_cast<IDxcIncludeHandler*>(this);
                    AddRef();
                    return S_OK;
                }
                *object = nullptr;
                return E_NOINTERFACE;
            }
            // Stack-owned for the duration of one Compile() call.
            ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --m_refs; }

        private:
            IDxcUtils* m_utils;
            const std::vector<fs::path>& m_dirs;
            std::vector<std::string>& m_deps;
            std::atomic<ULONG> m_refs{ 1 };
        };
    }

    u64 ShaderDesc::hash() const noexcept
    {
        u64 h = hashString(file);
        h = hashCombine(h, hashString(entry));
        h = hashCombine(h, hashString(profile));
        for (const auto& d : defines) h = hashCombine(h, hashString(d));
        if (!source.empty()) h = hashCombine(h, hashString(source));
        return h;
    }

    struct ShaderCompiler::ThreadCompiler
    {
        ComPtr<IDxcUtils> utils;
        ComPtr<IDxcCompiler3> compiler;
    };

    ShaderCompiler::ShaderCompiler(std::vector<std::string> shaderDirectories, std::string cacheDirectory, bool debugInfo)
        : m_debugInfo(debugInfo)
    {
        // Resolve shader directories relative to CWD first, then relative to the executable
        // (walking up a few levels so running from build/ or bin/ just works).
        wchar_t exeBuf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        const fs::path exeDir = fs::path(exeBuf).parent_path();

        for (const auto& dir : shaderDirectories)
        {
            std::error_code ec;
            fs::path found;
            if (fs::is_directory(dir, ec))
            {
                found = fs::absolute(dir, ec);
            }
            else
            {
                fs::path base = exeDir;
                for (int depth = 0; depth < 5 && found.empty(); ++depth)
                {
                    if (fs::is_directory(base / dir, ec)) found = base / dir;
                    if (!base.has_parent_path() || base.parent_path() == base) break;
                    base = base.parent_path();
                }
            }
            if (!found.empty()) m_dirs.push_back(found);
            else GFX_LOG_WARN("Shader directory '{}' not found.", dir);
        }

        std::error_code ec;
        m_cacheDir = fs::absolute(cacheDirectory, ec);
        fs::create_directories(m_cacheDir, ec);

        // Prefer the dxcompiler.dll next to the executable (Windows SDK / Agility copy).
        m_dxcModule = LoadLibraryW((exeDir / L"dxcompiler.dll").c_str());
        if (!m_dxcModule) m_dxcModule = LoadLibraryW(L"dxcompiler.dll");
        if (m_dxcModule)
        {
            m_createInstance = reinterpret_cast<void*>(GetProcAddress(m_dxcModule, "DxcCreateInstance"));
        }
        if (!m_createInstance)
        {
            GFX_LOG_ERROR("dxcompiler.dll not found — shaders can only be loaded from the cache.");
        }
        else
        {
            GFX_LOG_INFO("DXC ready ({} shader dirs, cache '{}').", m_dirs.size(), m_cacheDir.string());
        }
        // The module is intentionally never unloaded: thread-local compiler instances may
        // outlive this object on worker threads.
    }

    ShaderCompiler::~ShaderCompiler() = default;

    ShaderCompiler::ThreadCompiler& ShaderCompiler::threadCompiler()
    {
        thread_local std::unordered_map<const ShaderCompiler*, std::unique_ptr<ThreadCompiler>> t_compilers;
        auto& slot = t_compilers[this];
        if (!slot)
        {
            slot = std::make_unique<ThreadCompiler>();
            auto create = reinterpret_cast<DxcCreateInstanceProc>(m_createInstance);
            checkHr(create(CLSID_DxcUtils, IID_PPV_ARGS(&slot->utils)), "DxcCreateInstance(Utils)");
            checkHr(create(CLSID_DxcCompiler, IID_PPV_ARGS(&slot->compiler)), "DxcCreateInstance(Compiler)");
        }
        return *slot;
    }

    fs::path ShaderCompiler::resolve(const std::string& file) const
    {
        std::error_code ec;
        if (fs::path(file).is_absolute() && fs::is_regular_file(file, ec)) return file;
        for (const auto& d : m_dirs)
        {
            if (fs::is_regular_file(d / file, ec)) return d / file;
        }
        return {};
    }

    Result<std::shared_ptr<const CompiledShader>> ShaderCompiler::compile(const ShaderDesc& desc)
    {
        if (!desc.isValid()) return std::unexpected(std::string("ShaderDesc is missing file or profile"));

        const u64 key = cacheKey(desc);
        if (auto cached = loadFromCache(key))
        {
            trackDependencies(*cached);
            return cached;
        }
        {
            std::unique_lock lock(m_compilingMutex);
            if (!m_compiling.insert(key).second)
            {
                m_compiled.wait(lock, [&] { return !m_compiling.contains(key); });
                m_compiling.insert(key);
                lock.unlock();
                if (auto cached = loadFromCache(key))
                {
                    lock.lock();
                    m_compiling.erase(key);
                    m_compiled.notify_all();
                    lock.unlock();
                    trackDependencies(*cached);
                    return cached;
                }
            }
        }
        auto result = compileSource(desc, key);
        {
            std::scoped_lock lock(m_compilingMutex);
            m_compiling.erase(key);
        }
        m_compiled.notify_all();
        return result;
    }

    u64 ShaderCompiler::cacheKey(const ShaderDesc& desc) const noexcept
    {
        return hashCombine(hashCombine(desc.hash(), m_debugInfo ? 1 : 0), kCacheVersion);
    }

    bool ShaderCompiler::exportCompiled(const ShaderDesc& desc, const fs::path& directory)
    {
        const u64 key = cacheKey(desc);
        if (!loadFromCache(key)) return false;  // missing, or older than its sources
        const std::string name = std::format("{:016x}.dxil", key);
        std::error_code ec;
        return fs::copy_file(m_cacheDir / name, directory / name, fs::copy_options::overwrite_existing, ec);
    }

    std::optional<u64> ShaderCompiler::contentHash(const std::string& path)
    {
        std::error_code ec;
        const auto time = fs::last_write_time(path, ec);
        if (ec) return std::nullopt;
        {
            std::scoped_lock lock(m_hashMutex);
            if (const auto it = m_fileHashes.find(path); it != m_fileHashes.end() && it->second.time == time) return it->second.hash;
        }
        const auto hash = hashFile(path);
        if (hash)
        {
            std::scoped_lock lock(m_hashMutex);
            m_fileHashes[path] = { time, *hash };
        }
        return hash;
    }

    std::string ShaderCompiler::portablePath(const std::string& path) const
    {
        for (const auto& d : m_dirs)
        {
            const fs::path rel = fs::path(path).lexically_relative(normalized(d));
            if (!rel.empty() && *rel.begin() != "..") return rel.generic_string();
        }
        return path;
    }

    std::string ShaderCompiler::localPath(const std::string& portable) const
    {
        if (fs::path(portable).is_absolute()) return portable;
        const fs::path found = resolve(portable);
        return found.empty() ? std::string() : normalized(found);
    }

    Result<std::shared_ptr<const CompiledShader>> ShaderCompiler::compileSource(const ShaderDesc& desc, u64 key)
    {
        const bool inMemory = !desc.source.empty();
        const fs::path path = inMemory ? fs::path(desc.file.empty() ? "Generated.hlsl" : desc.file) : resolve(desc.file);
        if (!inMemory && path.empty()) return std::unexpected(std::format("Shader file not found: {}", desc.file));
        if (!m_createInstance) return std::unexpected(std::string("DXC unavailable and no valid cache entry"));

        // T17.5: cache miss — the actual DXC compile is a CPU hitch; record it per scope.
        ACH_PROFILE_SCOPE("Shader compile (DXC miss)");
        ThreadCompiler& tc = threadCompiler();

        ComPtr<IDxcBlobEncoding> source;
        if (inMemory)
        {
            if (FAILED(tc.utils->CreateBlob(desc.source.data(), static_cast<UINT32>(desc.source.size()), DXC_CP_UTF8, &source)))
            {
                return std::unexpected(std::format("Failed to create DXC blob for {}", desc.file));
            }
        }
        else if (FAILED(tc.utils->LoadFile(path.c_str(), nullptr, &source)))
        {
            return std::unexpected(std::format("Failed to read shader: {}", path.string()));
        }

        std::vector<std::wstring> args;
        args.push_back(path.wstring());
        args.insert(args.end(), { L"-E", widen(desc.entry), L"-T", widen(desc.profile) });
        args.insert(args.end(), { L"-HV", L"2021", L"-Zpr", L"-all_resources_bound" });
        if (profileMinor(desc.profile) >= 2) args.push_back(L"-enable-16bit-types");
        if (m_debugInfo) args.insert(args.end(), { L"-Zi", L"-Qembed_debug", L"-Od" });
        else             args.insert(args.end(), { L"-O3", L"-Qstrip_debug" });
        for (const auto& d : m_dirs) args.insert(args.end(), { L"-I", d.wstring() });
        for (const auto& def : desc.defines) args.insert(args.end(), { L"-D", widen(def) });

        std::vector<LPCWSTR> argv;
        argv.reserve(args.size());
        for (const auto& a : args) argv.push_back(a.c_str());

        CompiledShader out{};
        if (!inMemory) out.dependencies.push_back(normalized(path));
        IncludeHandler includes(tc.utils.Get(), m_dirs, out.dependencies);

        DxcBuffer buffer{};
        buffer.Ptr      = source->GetBufferPointer();
        buffer.Size     = source->GetBufferSize();
        buffer.Encoding = DXC_CP_ACP;

        ComPtr<IDxcResult> result;
        HRESULT hr = tc.compiler->Compile(&buffer, argv.data(), static_cast<UINT32>(argv.size()), &includes, IID_PPV_ARGS(&result));
        if (SUCCEEDED(hr)) result->GetStatus(&hr);

        std::string diagnostics;
        if (result)
        {
            ComPtr<IDxcBlobUtf8> errors;
            if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors && errors->GetStringLength() > 0)
            {
                diagnostics.assign(errors->GetStringPointer(), errors->GetStringLength());
            }
        }
        if (FAILED(hr))
        {
            return std::unexpected(std::format("{} ({} / {}):\n{}", desc.file, desc.entry, desc.profile, diagnostics));
        }
        if (!diagnostics.empty())
        {
            GFX_LOG_WARN("Shader warnings in {} ({}):\n{}", desc.file, desc.entry, diagnostics);
        }

        ComPtr<IDxcBlob> object;
        if (FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) || !object)
        {
            return std::unexpected(std::format("DXC produced no bytecode for {}", desc.file));
        }
        const auto* bytes = static_cast<const u8*>(object->GetBufferPointer());
        out.bytecode.assign(bytes, bytes + object->GetBufferSize());
        out.bytecodeHash = hashBytes(out.bytecode.data(), out.bytecode.size());

        storeToCache(key, out);
        trackDependencies(out);
        return std::make_shared<const CompiledShader>(std::move(out));
    }

    std::shared_ptr<const CompiledShader> ShaderCompiler::loadFromCache(u64 key)
    {
        const fs::path file = m_cacheDir / std::format("{:016x}.dxil", key);
        auto data = readFile(file);
        if (!data) return nullptr;

        const u8* p   = data->data();
        const u8* end = p + data->size();
        auto read = [&](void* dst, usize n) {
            if (static_cast<usize>(end - p) < n) return false;
            std::memcpy(dst, p, n);
            p += n;
            return true;
        };

        u32 magic = 0, version = 0, depCount = 0;
        u64 storedKey = 0;
        if (!read(&magic, 4) || !read(&version, 4) || !read(&storedKey, 8) || !read(&depCount, 4)) return nullptr;
        if (magic != kCacheMagic || version != kCacheVersion || storedKey != key) return nullptr;

        auto shader = std::make_shared<CompiledShader>();
        for (u32 i = 0; i < depCount; ++i)
        {
            u32 len = 0;
            u64 storedHash = 0;
            if (!read(&len, 4) || static_cast<usize>(end - p) < len) return nullptr;
            std::string path(reinterpret_cast<const char*>(p), len);
            p += len;
            if (!read(&storedHash, 8)) return nullptr;

            path = localPath(path);
            const auto current = contentHash(path);
            if (!current || *current != storedHash) return nullptr;  // a dependency changed
            shader->dependencies.push_back(std::move(path));
        }

        u64 codeSize = 0;
        if (!read(&codeSize, 8) || static_cast<u64>(end - p) < codeSize) return nullptr;
        shader->bytecode.assign(p, p + codeSize);
        shader->bytecodeHash = hashBytes(shader->bytecode.data(), shader->bytecode.size());
        return shader;
    }

    void ShaderCompiler::storeToCache(u64 key, const CompiledShader& shader)
    {
        std::vector<u8> blob;
        auto write = [&](const void* src, usize n) {
            const auto* b = static_cast<const u8*>(src);
            blob.insert(blob.end(), b, b + n);
        };

        const u32 depCount = static_cast<u32>(shader.dependencies.size());
        write(&kCacheMagic, 4);
        write(&kCacheVersion, 4);
        write(&key, 8);
        write(&depCount, 4);
        for (const auto& dep : shader.dependencies)
        {
            const std::string path = portablePath(dep);
            const u32 len = static_cast<u32>(path.size());
            const u64 h   = contentHash(dep).value_or(0);
            write(&len, 4);
            write(path.data(), len);
            write(&h, 8);
        }
        const u64 codeSize = shader.bytecode.size();
        write(&codeSize, 8);
        write(shader.bytecode.data(), shader.bytecode.size());

        // Write to a temp file then rename, so a crash never leaves a truncated entry.
        const fs::path final = m_cacheDir / std::format("{:016x}.dxil", key);
        const fs::path tmp   = final.string() + std::format(".{}.tmp", GetCurrentThreadId());
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return;
            f.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
        }
        std::error_code ec;
        fs::rename(tmp, final, ec);
        if (ec) fs::remove(tmp, ec);
    }

    void ShaderCompiler::trackDependencies(const CompiledShader& shader)
    {
        std::scoped_lock lock(m_mutex);
        for (const auto& dep : shader.dependencies)
        {
            if (m_tracked.contains(dep)) continue;
            std::error_code ec;
            const auto t = fs::last_write_time(dep, ec);
            if (!ec) m_tracked.emplace(dep, t);
        }
    }

    std::vector<std::string> ShaderCompiler::pollChangedFiles()
    {
        std::vector<std::string> changed;
        std::scoped_lock lock(m_mutex);
        for (auto& [path, time] : m_tracked)
        {
            std::error_code ec;
            const auto now = fs::last_write_time(path, ec);
            if (!ec && now != time)
            {
                time = now;
                changed.push_back(path);
            }
        }
        return changed;
    }
}

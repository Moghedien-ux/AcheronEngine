#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/Core/Logger.h>
#include <dxcapi.h>
#include <filesystem>

namespace acheron::rhi
{
    namespace
    {
        std::string wideToUtf8(const std::wstring& w)
        {
            if (w.empty()) return {};
            const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<usize>(len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
            return s;
        }

        std::filesystem::path findShaderRoot()
        {
            namespace fs = std::filesystem;
            // 1. Relative to current working directory
            if (fs::exists(fs::path("Shaders/Common.hlsli"))) return fs::absolute("Shaders");

            // 2. Relative to executable path
            wchar_t exeBuf[MAX_PATH]{};
            GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
            fs::path exeDir = fs::path(exeBuf).parent_path();
            for (int depth = 0; depth < 4; ++depth)
            {
                if (fs::exists(exeDir / "Shaders" / "Common.hlsli")) return exeDir / "Shaders";
                if (!exeDir.has_parent_path()) break;
                exeDir = exeDir.parent_path();
            }
            return fs::path("Shaders");
        }
    }

    struct D3D12ShaderCompiler::Impl
    {
        ComPtr<IDxcUtils> utils;
        ComPtr<IDxcCompiler3> compiler;
        ComPtr<IDxcIncludeHandler> includeHandler;
    };

    D3D12ShaderCompiler::D3D12ShaderCompiler()
        : m_impl(std::make_unique<Impl>())
    {
        checkHr(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&m_impl->utils)), "DxcCreateInstance(Utils)");
        checkHr(DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&m_impl->compiler)), "DxcCreateInstance(Compiler3)");
        checkHr(m_impl->utils->CreateDefaultIncludeHandler(&m_impl->includeHandler), "CreateDefaultIncludeHandler");

        m_includeDir = findShaderRoot().wstring();
        ACH_LOG_INFO("DXC", "DirectX Shader Compiler initialized (Shaders: {}).", wideToUtf8(m_includeDir));
    }

    D3D12ShaderCompiler::~D3D12ShaderCompiler() = default;

    Result<ShaderBytecode> D3D12ShaderCompiler::compileFromFile(
        const std::wstring& filePath,
        const std::wstring& entryPoint,
        const std::wstring& targetProfile,
        const std::vector<std::wstring>& defines)
    {
        namespace fs = std::filesystem;
        fs::path resolved = filePath;
        if (!fs::exists(resolved))
        {
            resolved = fs::path(m_includeDir) / filePath;
        }
        if (!fs::exists(resolved))
        {
            return std::unexpected("Shader file not found: " + wideToUtf8(resolved.wstring()));
        }

        ComPtr<IDxcBlobEncoding> sourceBlob;
        HRESULT hr = m_impl->utils->LoadFile(resolved.c_str(), nullptr, &sourceBlob);
        if (FAILED(hr))
        {
            return std::unexpected("DXC failed to load shader: " + wideToUtf8(resolved.wstring()));
        }

        DxcBuffer srcBuf{};
        srcBuf.Ptr      = sourceBlob->GetBufferPointer();
        srcBuf.Size     = sourceBlob->GetBufferSize();
        srcBuf.Encoding = DXC_CP_ACP;

        std::vector<std::wstring> ownedArgs = {
            resolved.filename().wstring(),
            L"-E", entryPoint,
            L"-T", targetProfile,
            L"-I", m_includeDir,
            L"-HV", L"2021",
            L"-Ges"
        };

#if defined(_DEBUG)
        ownedArgs.push_back(L"-Zi");
        ownedArgs.push_back(L"-Qembed_debug");
        ownedArgs.push_back(L"-Od");
#else
        ownedArgs.push_back(L"-O3");
#endif

        for (const auto& def : defines)
        {
            ownedArgs.push_back(L"-D");
            ownedArgs.push_back(def);
        }

        std::vector<LPCWSTR> args;
        args.reserve(ownedArgs.size());
        for (const auto& a : ownedArgs) args.push_back(a.c_str());

        ComPtr<IDxcResult> result;
        hr = m_impl->compiler->Compile(
            &srcBuf,
            args.data(),
            static_cast<UINT32>(args.size()),
            m_impl->includeHandler.Get(),
            IID_PPV_ARGS(&result));

        if (FAILED(hr) || !result)
        {
            return std::unexpected("DXC Compile invocation failed: " + hrToString(hr));
        }

        ComPtr<IDxcBlobUtf8> errors;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) &&
            errors && errors->GetStringLength() > 0)
        {
            const std::string msg(errors->GetStringPointer(), errors->GetStringLength());
            HRESULT status = S_OK;
            result->GetStatus(&status);
            if (FAILED(status))
            {
                ACH_LOG_ERROR("DXC", "Shader compile failed ({} [{}]):\n{}",
                    wideToUtf8(resolved.filename().wstring()), wideToUtf8(entryPoint), msg);
                return std::unexpected(msg);
            }
            ACH_LOG_WARN("DXC", "Shader warning ({} [{}]):\n{}",
                wideToUtf8(resolved.filename().wstring()), wideToUtf8(entryPoint), msg);
        }

        HRESULT status = S_OK;
        result->GetStatus(&status);
        if (FAILED(status))
        {
            return std::unexpected("DXC compilation failed with status: " + hrToString(status));
        }

        ComPtr<IDxcBlob> obj;
        hr = result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), nullptr);
        if (FAILED(hr) || !obj)
        {
            return std::unexpected("DXC did not produce DXIL bytecode object.");
        }

        ShaderBytecode out;
        const auto* ptr = static_cast<const u8*>(obj->GetBufferPointer());
        out.data.assign(ptr, ptr + obj->GetBufferSize());
        return out;
    }

    Result<ShaderBytecode> D3D12ShaderCompiler::compileFromSource(
        const std::string& hlslSource,
        const std::wstring& virtualName,
        const std::wstring& entryPoint,
        const std::wstring& targetProfile,
        const std::vector<std::wstring>& defines)
    {
        if (hlslSource.empty()) return std::unexpected("Empty HLSL source buffer.");

        DxcBuffer srcBuf{};
        srcBuf.Ptr      = hlslSource.data();
        srcBuf.Size     = hlslSource.size();
        srcBuf.Encoding = DXC_CP_UTF8;

        std::vector<std::wstring> ownedArgs = {
            virtualName,
            L"-E", entryPoint,
            L"-T", targetProfile,
            L"-I", m_includeDir,
            L"-HV", L"2021",
            L"-Ges",
            L"-O3"
        };
        for (const auto& def : defines)
        {
            ownedArgs.push_back(L"-D");
            ownedArgs.push_back(def);
        }

        std::vector<LPCWSTR> args;
        args.reserve(ownedArgs.size());
        for (const auto& a : ownedArgs) args.push_back(a.c_str());

        ComPtr<IDxcResult> result;
        const HRESULT hr = m_impl->compiler->Compile(
            &srcBuf, args.data(), static_cast<UINT32>(args.size()),
            m_impl->includeHandler.Get(), IID_PPV_ARGS(&result));
        if (FAILED(hr) || !result)
            return std::unexpected("DXC in-memory compile invocation failed: " + hrToString(hr));

        ComPtr<IDxcBlobUtf8> errors;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) &&
            errors && errors->GetStringLength() > 0)
        {
            const std::string msg(errors->GetStringPointer(), errors->GetStringLength());
            HRESULT status = S_OK;
            result->GetStatus(&status);
            if (FAILED(status)) return std::unexpected(msg);
            ACH_LOG_WARN("DXC", "Shader warning ({}):\n{}", wideToUtf8(virtualName), msg);
        }

        HRESULT status = S_OK;
        result->GetStatus(&status);
        if (FAILED(status)) return std::unexpected("DXC compile failed: " + hrToString(status));

        ComPtr<IDxcBlob> obj;
        if (FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), nullptr)) || !obj)
            return std::unexpected("DXC returned no DXIL bytecode.");

        ShaderBytecode out;
        const auto* ptr = static_cast<const u8*>(obj->GetBufferPointer());
        out.data.assign(ptr, ptr + obj->GetBufferSize());
        return out;
    }
}

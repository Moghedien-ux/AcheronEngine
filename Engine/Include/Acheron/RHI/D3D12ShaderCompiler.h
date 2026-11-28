#pragma once

#include <Acheron/RHI/D3D12Common.h>
#include <string>
#include <vector>

namespace acheron::rhi
{
    struct ShaderBytecode
    {
        std::vector<u8> data;

        [[nodiscard]] D3D12_SHADER_BYTECODE view() const noexcept
        {
            return { data.data(), data.size() };
        }
        [[nodiscard]] bool isValid() const noexcept { return !data.empty(); }
    };

    class D3D12ShaderCompiler final : NonCopyable
    {
    public:
        D3D12ShaderCompiler();
        ~D3D12ShaderCompiler();

        [[nodiscard]] Result<ShaderBytecode> compileFromFile(
            const std::wstring& filePath,
            const std::wstring& entryPoint,
            const std::wstring& targetProfile,
            const std::vector<std::wstring>& defines = {});

        [[nodiscard]] Result<ShaderBytecode> compileFromSource(
            const std::string& hlslSource,
            const std::wstring& virtualName,
            const std::wstring& entryPoint,
            const std::wstring& targetProfile,
            const std::vector<std::wstring>& defines = {});

        void setShaderSearchDir(const std::wstring& dir) { m_includeDir = dir; }
        [[nodiscard]] const std::wstring& shaderSearchDir() const noexcept { return m_includeDir; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        std::wstring m_includeDir{ L"Shaders" };
    };
}

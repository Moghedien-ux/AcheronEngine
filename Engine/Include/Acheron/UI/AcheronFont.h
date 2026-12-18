#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <array>
#include <string_view>

namespace acheron::ui
{
    enum class FontId : u8
    {
        Regular = 0, // Segoe UI 15px
        Bold    = 1, // Segoe UI SemiBold 15px
        Small   = 2, // Segoe UI 12.5px
        Mono    = 3, // Consolas 14px
        Count   = 4
    };

    struct GlyphMetrics
    {
        f32 u0{ 0.0f }, v0{ 0.0f }, u1{ 0.0f }, v1{ 0.0f };
        f32 width{ 0.0f };
        f32 height{ 0.0f };
        f32 bearingX{ 0.0f };
        f32 bearingY{ 0.0f };
        f32 advance{ 0.0f };
    };

    struct FontFaceData
    {
        static constexpr u32 kFirstChar = 32;
        static constexpr u32 kLastChar  = 126;
        static constexpr u32 kGlyphCount = kLastChar - kFirstChar + 1;

        f32 pixelHeight{ 15.0f };
        f32 lineHeight{ 20.0f };
        f32 ascent{ 13.0f };
        std::array<GlyphMetrics, kGlyphCount> glyphs{};

        [[nodiscard]] const GlyphMetrics& glyph(char c) const noexcept
        {
            const u32 uc = static_cast<u8>(c);
            if (uc < kFirstChar || uc > kLastChar) return glyphs[0];
            return glyphs[uc - kFirstChar];
        }
    };

    // Native Win32 GDI Supersampled TrueType Font Atlas Baker (zero external font libraries!)
    class FontAtlas final : NonCopyable
    {
    public:
        static constexpr u32 kAtlasSize = 1024;

        FontAtlas() = default;

        // Bakes 4 crisp supersampled TrueType faces into CPU RGBA8 pixels and uploads to DX12 GPU texture
        bool build(rhi::D3D12Device* deviceOrNull = nullptr);

        [[nodiscard]] const FontFaceData& face(FontId id) const noexcept
        {
            return m_faces[static_cast<usize>(id) % static_cast<usize>(FontId::Count)];
        }

        [[nodiscard]] Vec2 measureText(FontId id, std::string_view text) const noexcept;
        [[nodiscard]] usize charIndexAtX(FontId id, std::string_view text, f32 localX) const noexcept;
        [[nodiscard]] f32 lineHeight(FontId id) const noexcept { return face(id).lineHeight; }

        [[nodiscard]] const rhi::GpuTexture& texture() const noexcept { return m_gpuTex; }
        [[nodiscard]] bool isBuilt() const noexcept { return m_built; }

    private:
        std::array<FontFaceData, static_cast<usize>(FontId::Count)> m_faces{};
        rhi::GpuTexture m_gpuTex;
        bool m_built{ false };
    };
}

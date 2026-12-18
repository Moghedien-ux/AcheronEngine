#include <Acheron/UI/AcheronFont.h>
#include <Acheron/Core/Logger.h>
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace acheron::ui
{
    bool FontAtlas::build(rhi::D3D12Device* deviceOrNull)
    {
        // Rasterize at 2x supersampling onto a Win32 DIBSection, then 2x2 box-filter downsample into 1024x1024 RGBA8!
        constexpr u32 kSuper = 2;
        constexpr u32 kCellMax = 96; // max 2x glyph cell box

        HDC hdc = CreateCompatibleDC(nullptr);
        if (!hdc) return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = static_cast<LONG>(kCellMax);
        bmi.bmiHeader.biHeight      = -static_cast<LONG>(kCellMax); // top-down
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        u8* dibPixels = nullptr;
        HBITMAP hbm = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&dibPixels), nullptr, 0);
        if (!hbm || !dibPixels)
        {
            DeleteDC(hdc);
            return false;
        }
        HGDIOBJ oldBm = SelectObject(hdc, hbm);
        SetBkMode(hdc, OPAQUE);
        SetBkColor(hdc, RGB(0, 0, 0));
        SetTextColor(hdc, RGB(255, 255, 255));

        std::vector<u8> atlasRgba(static_cast<usize>(kAtlasSize) * kAtlasSize * 4, 0u);
        u32 cursorX = 2;
        u32 cursorY = 2;
        u32 rowH    = 0;

        struct FaceSpec
        {
            const wchar_t* family;
            f32 pxSize;
            int weight;
        };
        const FaceSpec specs[static_cast<usize>(FontId::Count)] = {
            { L"Segoe UI", 15.0f, FW_NORMAL   },
            { L"Segoe UI", 15.0f, FW_SEMIBOLD },
            { L"Segoe UI", 12.5f, FW_NORMAL   },
            { L"Consolas", 14.0f, FW_NORMAL   }
        };

        for (usize fi = 0; fi < static_cast<usize>(FontId::Count); ++fi)
        {
            const auto& sp = specs[fi];
            auto& faceData = m_faces[fi];
            faceData.pixelHeight = sp.pxSize;

            const int h2x = -static_cast<int>(std::round(sp.pxSize * static_cast<f32>(kSuper)));
            HFONT hFont = CreateFontW(
                h2x, 0, 0, 0, sp.weight, FALSE, FALSE, FALSE,
                ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, sp.family);
            if (!hFont) continue;

            HGDIOBJ oldFont = SelectObject(hdc, hFont);

            TEXTMETRICW tm{};
            GetTextMetricsW(hdc, &tm);
            const u32 glyphBoxH2x = (std::min)(kCellMax - 4u, static_cast<u32>(tm.tmHeight + 4));
            const u32 glyphBoxH   = (glyphBoxH2x + kSuper - 1) / kSuper;
            faceData.ascent     = static_cast<f32>(tm.tmAscent) / static_cast<f32>(kSuper);
            faceData.lineHeight = static_cast<f32>(tm.tmHeight + tm.tmExternalLeading) / static_cast<f32>(kSuper) + 2.0f;

            for (u32 ch = FontFaceData::kFirstChar; ch <= FontFaceData::kLastChar; ++ch)
            {
                wchar_t wch = static_cast<wchar_t>(ch);
                ABC abc{};
                f32 adv2x = 0.0f;
                int leftPad2x = 2;
                u32 glyphW2x  = 0;

                if (GetCharABCWidthsW(hdc, ch, ch, &abc))
                {
                    adv2x    = static_cast<f32>(abc.abcA + static_cast<int>(abc.abcB) + abc.abcC);
                    leftPad2x = (abc.abcA < 0) ? (-abc.abcA + 2) : 2;
                    glyphW2x = static_cast<u32>((std::max)(2, static_cast<int>(abc.abcB) + leftPad2x + 4));
                }
                else
                {
                    SIZE sz{};
                    GetTextExtentPoint32W(hdc, &wch, 1, &sz);
                    adv2x    = static_cast<f32>(sz.cx);
                    glyphW2x = static_cast<u32>((std::max)(2L, sz.cx + 4L));
                }
                glyphW2x = (std::min)(glyphW2x, kCellMax - 2u);
                const u32 glyphW = (glyphW2x + kSuper - 1) / kSuper;

                // Clear DIB cell
                std::memset(dibPixels, 0, static_cast<usize>(kCellMax) * kCellMax * 4);
                const int drawX = leftPad2x - (abc.abcA > 0 ? abc.abcA : 0);
                TextOutW(hdc, drawX, 2, &wch, 1);

                // Advance atlas cursor
                if (cursorX + glyphW + 2 >= kAtlasSize)
                {
                    cursorX = 2;
                    cursorY += rowH + 2;
                    rowH = 0;
                }
                if (cursorY + glyphBoxH + 2 >= kAtlasSize) break;

                // 2x2 box downsample + mild gamma contrast lift for ultra-crisp Dark-UI text rendering
                for (u32 y = 0; y < glyphBoxH; ++y)
                {
                    for (u32 x = 0; x < glyphW; ++x)
                    {
                        u32 sum = 0;
                        for (u32 sy = 0; sy < kSuper; ++sy)
                        {
                            const u32 py = (std::min)(kCellMax - 1u, y * kSuper + sy);
                            for (u32 sx = 0; sx < kSuper; ++sx)
                            {
                                const u32 px = (std::min)(kCellMax - 1u, x * kSuper + sx);
                                const usize sIdx = (static_cast<usize>(py) * kCellMax + px) * 4;
                                // Luminance from BGR
                                sum += (dibPixels[sIdx + 0] + dibPixels[sIdx + 1] * 2u + dibPixels[sIdx + 2]) / 4u;
                            }
                        }
                        const f32 norm = std::clamp(static_cast<f32>(sum) / (255.0f * static_cast<f32>(kSuper * kSuper)), 0.0f, 1.0f);
                        // Gentle sRGB-aware alpha curve keeps thin Segoe UI strokes razor-sharp on dark slate
                        const u8 alpha = static_cast<u8>(std::clamp(std::pow(norm, 0.78f) * 255.0f + 0.5f, 0.0f, 255.0f));
                        const usize dIdx = (static_cast<usize>(cursorY + y) * kAtlasSize + (cursorX + x)) * 4;
                        atlasRgba[dIdx + 0] = 255;
                        atlasRgba[dIdx + 1] = 255;
                        atlasRgba[dIdx + 2] = 255;
                        atlasRgba[dIdx + 3] = alpha;
                    }
                }

                auto& gm = faceData.glyphs[ch - FontFaceData::kFirstChar];
                const f32 invA = 1.0f / static_cast<f32>(kAtlasSize);
                gm.u0       = static_cast<f32>(cursorX) * invA;
                gm.v0       = static_cast<f32>(cursorY) * invA;
                gm.u1       = static_cast<f32>(cursorX + glyphW) * invA;
                gm.v1       = static_cast<f32>(cursorY + glyphBoxH) * invA;
                gm.width    = static_cast<f32>(glyphW);
                gm.height   = static_cast<f32>(glyphBoxH);
                gm.bearingX = static_cast<f32>((abc.abcA > 0 ? abc.abcA : 0) - leftPad2x) / static_cast<f32>(kSuper);
                gm.bearingY = -1.0f;
                gm.advance  = adv2x / static_cast<f32>(kSuper);

                cursorX += glyphW + 2;
                rowH = (std::max)(rowH, glyphBoxH);
            }

            SelectObject(hdc, oldFont);
            DeleteObject(hFont);
        }

        SelectObject(hdc, oldBm);
        DeleteObject(hbm);
        DeleteDC(hdc);

        if (deviceOrNull)
        {
            m_gpuTex = rhi::GpuTexture::createTexture2D(
                *deviceOrNull, kAtlasSize, kAtlasSize, atlasRgba.data(),
                false, false, L"AcheronUI_FontAtlas");
        }

        m_built = true;
        ACH_LOG_INFO("AcheronUI", "Baked 2x supersampled TrueType GPU Font Atlas ({}x{}, 4 faces).", kAtlasSize, kAtlasSize);
        return true;
    }

    Vec2 FontAtlas::measureText(FontId id, std::string_view text) const noexcept
    {
        const auto& f = face(id);
        f32 maxW = 0.0f;
        f32 curW = 0.0f;
        u32 lines = 1;
        for (usize i = 0; i < text.size(); ++i)
        {
            const u8 b = static_cast<u8>(text[i]);
            char c = text[i];
            if (b >= 0x80u)
            {
                // Map common UTF-8 punctuation (em-dash, en-dash, arrow, multiply) cleanly to ASCII glyphs
                if (b == 0xE2u && i + 2 < text.size())
                {
                    const u8 b1 = static_cast<u8>(text[i + 1]);
                    const u8 b2 = static_cast<u8>(text[i + 2]);
                    if (b1 == 0x80u && (b2 == 0x94u || b2 == 0x93u)) c = '-';
                    else if (b1 == 0x86u && b2 == 0x92u)             c = '>';
                    else                                             c = ' ';
                    i += 2;
                }
                else if (b == 0xC3u && i + 1 < text.size())
                {
                    c = (static_cast<u8>(text[i + 1]) == 0x97u) ? 'x' : ' ';
                    i += 1;
                }
                else continue;
            }
            if (c == '\n')
            {
                maxW = (std::max)(maxW, curW);
                curW = 0.0f;
                ++lines;
            }
            else if (c == '\t')
            {
                curW += f.glyph(' ').advance * 4.0f;
            }
            else
            {
                curW += f.glyph(c).advance;
            }
        }
        maxW = (std::max)(maxW, curW);
        return { maxW, static_cast<f32>(lines) * f.lineHeight };
    }

    usize FontAtlas::charIndexAtX(FontId id, std::string_view text, f32 localX) const noexcept
    {
        if (localX <= 0.0f) return 0;
        const auto& f = face(id);
        f32 curX = 0.0f;
        for (usize i = 0; i < text.size(); ++i)
        {
            const f32 adv = (text[i] == '\t') ? (f.glyph(' ').advance * 4.0f) : f.glyph(text[i]).advance;
            if (localX < curX + adv * 0.5f) return i;
            curX += adv;
        }
        return text.size();
    }
}

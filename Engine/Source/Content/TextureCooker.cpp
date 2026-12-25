#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Content/Storage.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <vector>
#include <dxgiformat.h>
#include <windows.h>

// =====================================================================================
// Texture cooking: mip chain generation + block compression, written from scratch.
//
//  * BC1: principal-axis endpoint fit, inset, nearest-index assignment, then one
//    least-squares endpoint refinement pass (kept only if it lowers the block error).
//  * BC4 (and BC5 = 2 x BC4, BC3 alpha): min/max endpoints in 8-value mode, nearest index.
//  * Mips are filtered in linear space (sRGB decoded), normal maps are renormalized.
// =====================================================================================

namespace acheron::content
{
    namespace
    {
        void parallelRows(JobSystem* jobs, u32 count, const std::function<void(u32 begin, u32 end)>& body)
        {
            if (jobs && count > 8)
            {
                jobs->parallelFor(count, 4, [&](usize b, usize e) { body(static_cast<u32>(b), static_cast<u32>(e)); });
            }
            else
            {
                body(0, count);
            }
        }

        const std::array<f32, 256>& srgbToLinearLut()
        {
            static const std::array<f32, 256> lut = [] {
                std::array<f32, 256> t{};
                for (u32 i = 0; i < 256; ++i)
                {
                    const f32 c = static_cast<f32>(i) / 255.0f;
                    t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                }
                return t;
            }();
            return lut;
        }

        constexpr u32 kLinearToSrgbSize = 16384;
        const std::vector<u8>& linearToSrgbLut()
        {
            static const std::vector<u8> lut = [] {
                std::vector<u8> t(kLinearToSrgbSize + 1);
                for (u32 i = 0; i <= kLinearToSrgbSize; ++i)
                {
                    const f32 c = static_cast<f32>(i) / static_cast<f32>(kLinearToSrgbSize);
                    const f32 s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
                    t[i] = static_cast<u8>(std::clamp(s, 0.0f, 1.0f) * 255.0f + 0.5f);
                }
                return t;
            }();
            return lut;
        }

        u8 toUnorm8(f32 v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

        struct FloatImage
        {
            u32 width{ 0 }, height{ 0 };
            std::vector<f32> px;  // RGBA
        };

        FloatImage toFloat(const u8* rgba, u32 w, u32 h, TextureKind kind, JobSystem* jobs)
        {
            FloatImage img{ w, h, std::vector<f32>(static_cast<usize>(w) * h * 4) };
            const auto& lut = srgbToLinearLut();
            parallelRows(jobs, h, [&](u32 y0, u32 y1) {
                for (u32 y = y0; y < y1; ++y)
                {
                    for (u32 x = 0; x < w; ++x)
                    {
                        const usize i = (static_cast<usize>(y) * w + x) * 4;
                        const u8* s = rgba + i;
                        f32* d = img.px.data() + i;
                        if (kind == TextureKind::Color)
                        {
                            d[0] = lut[s[0]]; d[1] = lut[s[1]]; d[2] = lut[s[2]];
                        }
                        else if (kind == TextureKind::Normal)
                        {
                            f32 nx = s[0] / 127.5f - 1.0f, ny = s[1] / 127.5f - 1.0f;
                            f32 nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
                            const f32 len = std::sqrt(nx * nx + ny * ny + nz * nz);
                            if (len > 1e-6f) { nx /= len; ny /= len; nz /= len; }
                            d[0] = nx; d[1] = ny; d[2] = nz;
                        }
                        else
                        {
                            d[0] = s[0] / 255.0f; d[1] = s[1] / 255.0f; d[2] = s[2] / 255.0f;
                        }
                        d[3] = s[3] / 255.0f;
                    }
                }
            });
            return img;
        }

        FloatImage downsample(const FloatImage& src, TextureKind kind, JobSystem* jobs)
        {
            const u32 w = (std::max)(1u, src.width / 2), h = (std::max)(1u, src.height / 2);
            FloatImage dst{ w, h, std::vector<f32>(static_cast<usize>(w) * h * 4) };
            parallelRows(jobs, h, [&](u32 y0, u32 y1) {
                for (u32 y = y0; y < y1; ++y)
                {
                    for (u32 x = 0; x < w; ++x)
                    {
                        f32 sum[4] = { 0, 0, 0, 0 };
                        for (u32 dy = 0; dy < 2; ++dy)
                        {
                            for (u32 dx = 0; dx < 2; ++dx)
                            {
                                const u32 sx = (std::min)(x * 2 + dx, src.width - 1), sy = (std::min)(y * 2 + dy, src.height - 1);
                                const f32* s = src.px.data() + (static_cast<usize>(sy) * src.width + sx) * 4;
                                for (u32 c = 0; c < 4; ++c) sum[c] += s[c];
                            }
                        }
                        f32* d = dst.px.data() + (static_cast<usize>(y) * w + x) * 4;
                        for (u32 c = 0; c < 4; ++c) d[c] = sum[c] * 0.25f;
                        if (kind == TextureKind::Normal)
                        {
                            const f32 len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                            if (len > 1e-6f) { d[0] /= len; d[1] /= len; d[2] /= len; }
                            else { d[0] = 0; d[1] = 0; d[2] = 1; }
                        }
                    }
                }
            });
            return dst;
        }

        std::vector<u8> toUnorm(const FloatImage& img, TextureKind kind, JobSystem* jobs)
        {
            std::vector<u8> out(static_cast<usize>(img.width) * img.height * 4);
            const auto& lut = linearToSrgbLut();
            parallelRows(jobs, img.height, [&](u32 y0, u32 y1) {
                for (usize i = static_cast<usize>(y0) * img.width; i < static_cast<usize>(y1) * img.width; ++i)
                {
                    const f32* s = img.px.data() + i * 4;
                    u8* d = out.data() + i * 4;
                    if (kind == TextureKind::Color)
                    {
                        for (u32 c = 0; c < 3; ++c)
                        {
                            d[c] = lut[static_cast<u32>(std::clamp(s[c], 0.0f, 1.0f) * kLinearToSrgbSize + 0.5f)];
                        }
                    }
                    else if (kind == TextureKind::Normal)
                    {
                        for (u32 c = 0; c < 3; ++c) d[c] = toUnorm8(s[c] * 0.5f + 0.5f);
                    }
                    else
                    {
                        for (u32 c = 0; c < 3; ++c) d[c] = toUnorm8(s[c]);
                    }
                    d[3] = toUnorm8(s[3]);
                }
            });
            return out;
        }

        // ---- BC1 -------------------------------------------------------------------------
        u16 pack565(const f32 c[3])
        {
            const u32 r = static_cast<u32>(std::clamp(c[0] * (31.0f / 255.0f) + 0.5f, 0.0f, 31.0f));
            const u32 g = static_cast<u32>(std::clamp(c[1] * (63.0f / 255.0f) + 0.5f, 0.0f, 63.0f));
            const u32 b = static_cast<u32>(std::clamp(c[2] * (31.0f / 255.0f) + 0.5f, 0.0f, 31.0f));
            return static_cast<u16>((r << 11) | (g << 5) | b);
        }

        void unpack565(u16 c, f32 out[3])
        {
            const u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
            out[0] = static_cast<f32>((r << 3) | (r >> 2));
            out[1] = static_cast<f32>((g << 2) | (g >> 4));
            out[2] = static_cast<f32>((b << 3) | (b >> 2));
        }

        // Assigns indices for endpoints (c0, c1) in 4-colour mode. Returns squared error.
        f32 bc1Indices(const f32 px[16][3], u16& c0, u16& c1, u32& indices)
        {
            if (c0 < c1) std::swap(c0, c1);
            f32 pal[4][3];
            unpack565(c0, pal[0]);
            unpack565(c1, pal[1]);
            for (u32 k = 0; k < 3; ++k)
            {
                pal[2][k] = (2.0f * pal[0][k] + pal[1][k]) / 3.0f;
                pal[3][k] = (pal[0][k] + 2.0f * pal[1][k]) / 3.0f;
            }
            indices = 0;
            f32 err = 0.0f;
            for (u32 i = 0; i < 16; ++i)
            {
                u32 best = 0;
                f32 bestD = 1e30f;
                const u32 count = (c0 == c1) ? 1u : 4u;
                for (u32 p = 0; p < count; ++p)
                {
                    const f32 dr = px[i][0] - pal[p][0], dg = px[i][1] - pal[p][1], db = px[i][2] - pal[p][2];
                    const f32 d = dr * dr * 0.299f + dg * dg * 0.587f + db * db * 0.114f;
                    if (d < bestD) { bestD = d; best = p; }
                }
                indices |= best << (2 * i);
                err += bestD;
            }
            return err;
        }

        void gatherBlock(const u8* rgba, u32 w, u32 h, u32 bx, u32 by, u8 out[64])
        {
            for (u32 y = 0; y < 4; ++y)
            {
                const u32 sy = (std::min)(by * 4 + y, h - 1);
                for (u32 x = 0; x < 4; ++x)
                {
                    const u32 sx = (std::min)(bx * 4 + x, w - 1);
                    std::memcpy(out + (y * 4 + x) * 4, rgba + (static_cast<usize>(sy) * w + sx) * 4, 4);
                }
            }
        }

        bool isBlockCompressed(DXGI_FORMAT f)
        {
            return f == DXGI_FORMAT_BC1_UNORM || f == DXGI_FORMAT_BC1_UNORM_SRGB || f == DXGI_FORMAT_BC3_UNORM ||
                   f == DXGI_FORMAT_BC3_UNORM_SRGB || f == DXGI_FORMAT_BC5_UNORM;
        }

        u32 blockBytesOf(DXGI_FORMAT f)
        {
            switch (f)
            {
            case DXGI_FORMAT_BC1_UNORM:
            case DXGI_FORMAT_BC1_UNORM_SRGB: return 8;
            case DXGI_FORMAT_BC3_UNORM:
            case DXGI_FORMAT_BC3_UNORM_SRGB:
            case DXGI_FORMAT_BC5_UNORM: return 16;
            default: return 4;  // RGBA8 texel
            }
        }

        void encodeBlock(DXGI_FORMAT format, const u8 block[64], u8* dst)
        {
            u8 channel[16];
            switch (format)
            {
            case DXGI_FORMAT_BC1_UNORM:
            case DXGI_FORMAT_BC1_UNORM_SRGB:
                encodeBC1(block, dst);
                break;
            case DXGI_FORMAT_BC3_UNORM:
            case DXGI_FORMAT_BC3_UNORM_SRGB:
                for (u32 i = 0; i < 16; ++i) channel[i] = block[i * 4 + 3];
                encodeBC4(channel, dst);
                encodeBC1(block, dst + 8);
                break;
            case DXGI_FORMAT_BC5_UNORM:
                for (u32 i = 0; i < 16; ++i) channel[i] = block[i * 4 + 0];
                encodeBC4(channel, dst);
                for (u32 i = 0; i < 16; ++i) channel[i] = block[i * 4 + 1];
                encodeBC4(channel, dst + 8);
                break;
            default: break;
            }
        }

        DXGI_FORMAT cookedFormat(TextureKind kind, bool bc, bool alpha)
        {
            switch (kind)
            {
            case TextureKind::Color:  return bc ? (alpha ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM_SRGB) : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            case TextureKind::Normal: return bc ? DXGI_FORMAT_BC5_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
            default:                  return bc ? (alpha ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_BC1_UNORM) : DXGI_FORMAT_R8G8B8A8_UNORM;
            }
        }

        // Closes `file`, checks it and moves it over `out`.
        bool finishFile(std::ofstream& file, const CookedTextureHeader& header, const std::filesystem::path& tmp, const std::filesystem::path& out, std::string* error)
        {
            file.seekp(0);
            file.write(reinterpret_cast<const char*>(&header), sizeof(header));
            file.close();
            std::error_code ec;
            if (!file)
            {
                std::filesystem::remove(tmp, ec);
                if (error) *error = std::format("write failed for '{}'", tmp.string());
                return false;
            }
            std::filesystem::rename(tmp, out, ec);
            if (ec)
            {
                std::filesystem::remove(out, ec);
                std::filesystem::rename(tmp, out, ec);
                if (ec)
                {
                    if (error) *error = std::format("cannot move '{}' into place: {}", tmp.string(), ec.message());
                    return false;
                }
            }
            return true;
        }

        std::vector<u8> encodeLevel(const u8* rgba, u32 w, u32 h, DXGI_FORMAT format, u32& rowPitch, u32& rows, JobSystem* jobs)
        {
            if (!isBlockCompressed(format))
            {
                rowPitch = w * 4;
                rows     = h;
                return std::vector<u8>(rgba, rgba + static_cast<usize>(w) * h * 4);
            }
            const u32 bw = (std::max)(1u, (w + 3) / 4), bh = (std::max)(1u, (h + 3) / 4);
            const u32 bb = blockBytesOf(format);
            rowPitch = bw * bb;
            rows     = bh;
            std::vector<u8> out(static_cast<usize>(rowPitch) * bh);
            parallelRows(jobs, bh, [&](u32 y0, u32 y1) {
                u8 block[64];
                for (u32 by = y0; by < y1; ++by)
                {
                    for (u32 bx = 0; bx < bw; ++bx)
                    {
                        gatherBlock(rgba, w, h, bx, by, block);
                        u8* dst = out.data() + static_cast<usize>(by) * rowPitch + static_cast<usize>(bx) * bb;
                        encodeBlock(format, block, dst);
                    }
                }
            });
            return out;
        }
    }

    // =================================================================================
    // Block encoders
    // =================================================================================
    void encodeBC1(const u8 rgba[64], u8 out[8])
    {
        f32 px[16][3];
        f32 mean[3] = { 0, 0, 0 };
        for (u32 i = 0; i < 16; ++i)
        {
            for (u32 k = 0; k < 3; ++k)
            {
                px[i][k] = rgba[i * 4 + k];
                mean[k] += px[i][k];
            }
        }
        for (f32& m : mean) m /= 16.0f;

        // Covariance + power iteration for the principal axis.
        f32 cov[6] = { 0, 0, 0, 0, 0, 0 };
        for (u32 i = 0; i < 16; ++i)
        {
            const f32 r = px[i][0] - mean[0], g = px[i][1] - mean[1], b = px[i][2] - mean[2];
            cov[0] += r * r; cov[1] += r * g; cov[2] += r * b;
            cov[3] += g * g; cov[4] += g * b; cov[5] += b * b;
        }
        f32 axis[3] = { 1.0f, 1.0f, 1.0f };
        for (u32 it = 0; it < 8; ++it)
        {
            const f32 x = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2];
            const f32 y = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2];
            const f32 z = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
            const f32 len = std::sqrt(x * x + y * y + z * z);
            if (len < 1e-6f) break;
            axis[0] = x / len; axis[1] = y / len; axis[2] = z / len;
        }

        f32 minT = 1e30f, maxT = -1e30f;
        for (u32 i = 0; i < 16; ++i)
        {
            const f32 t = (px[i][0] - mean[0]) * axis[0] + (px[i][1] - mean[1]) * axis[1] + (px[i][2] - mean[2]) * axis[2];
            minT = (std::min)(minT, t);
            maxT = (std::max)(maxT, t);
        }
        // Inset the endpoints by 1/16 of the range (reduces the error of the extremes).
        const f32 inset = (maxT - minT) / 16.0f;
        maxT -= inset;
        minT += inset;
        f32 e0[3], e1[3];
        for (u32 k = 0; k < 3; ++k)
        {
            e0[k] = std::clamp(mean[k] + axis[k] * maxT, 0.0f, 255.0f);
            e1[k] = std::clamp(mean[k] + axis[k] * minT, 0.0f, 255.0f);
        }

        u16 c0 = pack565(e0), c1 = pack565(e1);
        u32 indices = 0;
        f32 err = bc1Indices(px, c0, c1, indices);

        // One least-squares refinement of the endpoints for the chosen indices.
        if (c0 != c1)
        {
            static constexpr f32 kAlpha[4] = { 1.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f };
            f32 A = 0, B = 0, C = 0, X[3] = { 0, 0, 0 }, Y[3] = { 0, 0, 0 };
            for (u32 i = 0; i < 16; ++i)
            {
                const f32 a = kAlpha[(indices >> (2 * i)) & 3], b = 1.0f - a;
                A += a * a; B += a * b; C += b * b;
                for (u32 k = 0; k < 3; ++k) { X[k] += a * px[i][k]; Y[k] += b * px[i][k]; }
            }
            const f32 det = A * C - B * B;
            if (std::abs(det) > 1e-4f)
            {
                f32 r0[3], r1[3];
                for (u32 k = 0; k < 3; ++k)
                {
                    r0[k] = std::clamp((C * X[k] - B * Y[k]) / det, 0.0f, 255.0f);
                    r1[k] = std::clamp((A * Y[k] - B * X[k]) / det, 0.0f, 255.0f);
                }
                u16 n0 = pack565(r0), n1 = pack565(r1);
                u32 nIdx = 0;
                const f32 nErr = bc1Indices(px, n0, n1, nIdx);
                if (nErr < err)
                {
                    c0 = n0; c1 = n1; indices = nIdx; err = nErr;
                }
            }
        }

        out[0] = static_cast<u8>(c0 & 0xFF);
        out[1] = static_cast<u8>(c0 >> 8);
        out[2] = static_cast<u8>(c1 & 0xFF);
        out[3] = static_cast<u8>(c1 >> 8);
        std::memcpy(out + 4, &indices, 4);
    }

    void encodeBC4(const u8 values[16], u8 out[8])
    {
        u8 mn = 255, mx = 0;
        for (u32 i = 0; i < 16; ++i)
        {
            mn = (std::min)(mn, values[i]);
            mx = (std::max)(mx, values[i]);
        }
        out[0] = mx;
        out[1] = mn;
        u64 bits = 0;
        if (mx != mn)
        {
            // 8-value mode (r0 > r1): idx 0 = r0, 1 = r1, 2..7 = (8-i)/7 r0 + (i-1)/7 r1
            i32 pal[8];
            pal[0] = mx;
            pal[1] = mn;
            for (i32 i = 2; i < 8; ++i) pal[i] = ((8 - i) * mx + (i - 1) * mn + 3) / 7;
            for (u32 i = 0; i < 16; ++i)
            {
                u32 best = 0;
                i32 bestD = 1 << 30;
                for (u32 p = 0; p < 8; ++p)
                {
                    const i32 d = std::abs(static_cast<i32>(values[i]) - pal[p]);
                    if (d < bestD) { bestD = d; best = p; }
                }
                bits |= static_cast<u64>(best) << (3 * i);
            }
        }
        for (u32 b = 0; b < 6; ++b) out[2 + b] = static_cast<u8>((bits >> (8 * b)) & 0xFF);
    }

    // =================================================================================
    // Cooking
    // =================================================================================
    void fillCutoutColor(std::vector<u8>& rgba, u32 width, u32 height)
    {
        // Pull: averages of the solid texels down to one texel. Push: holes take the colour of the level below.
        struct Level { u32 w, h; std::vector<u8> px; };  // rgb, solid
        std::vector<Level> levels;
        const auto halve = [](u32 w, u32 h, const u8* src, u8 solid) {
            Level d{ (w + 1) / 2, (h + 1) / 2, {} };
            d.px.resize(static_cast<usize>(d.w) * d.h * 4);
            for (u32 y = 0; y < d.h; ++y)
                for (u32 x = 0; x < d.w; ++x)
                {
                    u32 sum[3] = {}, n = 0;
                    for (u32 k = 0; k < 4; ++k)
                    {
                        const u32 sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1);
                        if (sx >= w || sy >= h) continue;
                        const u8* s = src + (static_cast<usize>(sy) * w + sx) * 4;
                        if (s[3] < solid) continue;
                        for (u32 c = 0; c < 3; ++c) sum[c] += s[c];
                        ++n;
                    }
                    u8* o = d.px.data() + (static_cast<usize>(y) * d.w + x) * 4;
                    if (n) for (u32 c = 0; c < 3; ++c) o[c] = static_cast<u8>((sum[c] + n / 2) / n);
                    o[3] = n ? 1 : 0;
                }
            return d;
        };
        if (width == 0 || height == 0 || rgba.size() < static_cast<usize>(width) * height * 4) return;
        levels.push_back(halve(width, height, rgba.data(), 128));
        while (levels.back().w > 1 || levels.back().h > 1)
        {
            const Level& s = levels.back();
            levels.push_back(halve(s.w, s.h, s.px.data(), 1));
        }
        if (!levels.back().px[3]) return;  // nothing solid at all
        const auto push = [](const Level& from, u32 w, u32 h, u8* px, u8 solid) {
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x)
                    if (u8* o = px + (static_cast<usize>(y) * w + x) * 4; o[3] < solid)
                        std::memcpy(o, from.px.data() + (static_cast<usize>(y / 2) * from.w + x / 2) * 4, 3);
        };
        for (usize l = levels.size() - 1; l-- > 0;) push(levels[l + 1], levels[l].w, levels[l].h, levels[l].px.data(), 1);
        push(levels[0], width, height, rgba.data(), 128);
    }

    bool cookTexture(const u8* rgba, u32 width, u32 height, TextureKind kind, const std::filesystem::path& out,
                     JobSystem* jobs, std::string* error)
    {
        auto fail = [&](std::string msg) {
            if (error) *error = std::move(msg);
            return false;
        };
        if (!rgba || width == 0 || height == 0) return fail("empty image");

        bool hasAlpha = false;
        if (kind != TextureKind::Normal)
        {
            const usize n = static_cast<usize>(width) * height;
            for (usize i = 0; i < n && !hasAlpha; ++i) hasAlpha = rgba[i * 4 + 3] < 250;
        }

        const bool bc = (width % 4 == 0) && (height % 4 == 0);
        const DXGI_FORMAT format = cookedFormat(kind, bc, hasAlpha);
        if (wantsTiledLayout(width, height))
            return cookTextureTiled(width, height, kind, hasAlpha, [&](u32 y0, u32 y1, u8* dst) {
                std::memcpy(dst, rgba + static_cast<usize>(y0) * width * 4, static_cast<usize>(y1 - y0) * width * 4);
            }, out, jobs, error);

        u32 mipCount = 1;
        for (u32 m = (std::max)(width, height); m > 1; m >>= 1) ++mipCount;
        mipCount = (std::min)(mipCount, kCookedMaxMips);

        CookedTextureHeader header{};
        header.format     = static_cast<u32>(format);
        header.width      = width;
        header.height     = height;
        header.mipCount   = mipCount;
        header.blockBytes = blockBytesOf(format);
        header.blockDim   = isBlockCompressed(format) ? 4u : 1u;

        std::filesystem::path tmp = out;
        tmp += ".tmp";
        std::error_code ec;
        std::filesystem::create_directories(out.parent_path(), ec);
        std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
        if (!file) return fail(std::format("cannot write '{}'", tmp.string()));
        file.write(reinterpret_cast<const char*>(&header), sizeof(header));

        u64 offset = sizeof(header);
        FloatImage level;
        std::vector<u8> levelBytes;
        u32 w = width, h = height;
        for (u32 m = 0; m < mipCount; ++m)
        {
            const u8* src = rgba;
            if (m > 0)
            {
                level      = (m == 1) ? downsample(toFloat(rgba, width, height, kind, jobs), kind, jobs) : downsample(level, kind, jobs);
                levelBytes = toUnorm(level, kind, jobs);
                src        = levelBytes.data();
            }
            u32 rowPitch = 0, rows = 0;
            const std::vector<u8> encoded = encodeLevel(src, w, h, format, rowPitch, rows, jobs);
            file.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));

            auto& mip   = header.mips[m];
            mip.offset   = offset;
            mip.size     = static_cast<u32>(encoded.size());
            mip.rowPitch = rowPitch;
            mip.rows     = rows;
            mip.width    = w;
            mip.height   = h;
            offset += encoded.size();
            w = (std::max)(1u, w / 2);
            h = (std::max)(1u, h / 2);
        }
        return finishFile(file, header, tmp, out, error);
    }

    // =================================================================================
    // Tiled cooking (T10.7): the mip pyramid is built from strips one tile row high. A full strip of a level is
    // encoded and halved into the strip of the next level, which goes on the same way once it is full.
    // =================================================================================
    namespace
    {
        bool cookTiled(u32 width, u32 height, TextureKind kind, bool alpha, const TextureRowSource& rows, const std::filesystem::path& out,
                       JobSystem* jobs, std::string* error)
        {
            const DXGI_FORMAT format = cookedFormat(kind, true, alpha);
            CookedTextureHeader header{};
            header.format     = static_cast<u32>(format);
            header.width      = width;
            header.height     = height;
            header.blockBytes = blockBytesOf(format);
            header.blockDim   = 4;
            header.mipCount   = 1;
            for (u32 m = (std::max)(width, height); m > 1; m >>= 1) ++header.mipCount;
            header.mipCount = (std::min)(header.mipCount, kCookedMaxMips);
            const TextureTileShape shape = textureTileShape(header.blockBytes, header.blockDim);

            u64 offset = sizeof(header);
            for (u32 m = 0; m < header.mipCount; ++m)
            {
                auto& mip    = header.mips[m];
                mip.width    = (std::max)(1u, width >> m);
                mip.height   = (std::max)(1u, height >> m);
                mip.rowPitch = (std::max)(1u, (mip.width + 3) / 4) * header.blockBytes;
                mip.rows     = (std::max)(1u, (mip.height + 3) / 4);
                mip.size     = mip.rowPitch * mip.rows;
                mip.offset   = offset;
                mip.tiled    = mip.width >= shape.width && mip.height >= shape.height ? 1u : 0u;
                offset += mip.size;
            }

            std::filesystem::path tmp = out;
            tmp += ".tmp";
            std::error_code ec;
            std::filesystem::create_directories(out.parent_path(), ec);
            std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
            if (!file)
            {
                if (error) *error = std::format("cannot write '{}'", tmp.string());
                return false;
            }
            file.write(reinterpret_cast<const char*>(&header), sizeof(header));

            struct Strip
            {
                FloatImage image;    // one row of tiles; the whole mip below the tile size
                u32 filled{ 0 };     // rows
                u32 tileRow{ 0 };
            };
            std::vector<Strip> strips(header.mipCount);

            // Mips below the tile size, from the first one on.
            const auto writeTail = [&](u32 m) {
                FloatImage level = std::move(strips[m].image);
                for (; m < header.mipCount; ++m)
                {
                    u32 pitch = 0, blockRows = 0;
                    const std::vector<u8> texels = toUnorm(level, kind, jobs);
                    const std::vector<u8> encoded = encodeLevel(texels.data(), level.width, level.height, format, pitch, blockRows, jobs);
                    file.seekp(static_cast<std::streamoff>(header.mips[m].offset));
                    file.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
                    if (m + 1 < header.mipCount) level = downsample(level, kind, jobs);
                }
            };
            const auto writeTiles = [&](u32 m, u32 tileRow, const u8* texels) {
                const u32 w = header.mips[m].width, tilesX = w / shape.width, bw = shape.width / 4, bh = shape.height / 4;
                std::vector<u8> bytes(static_cast<usize>(tilesX) * kTextureTileBytes);
                parallelRows(jobs, tilesX * bh, [&](u32 b, u32 e) {  // a row of blocks of one tile each
                    u8 block[64];
                    for (u32 i = b; i < e; ++i)
                    {
                        const u32 tile = i / bh, by = i % bh;
                        for (u32 bx = 0; bx < bw; ++bx)
                        {
                            gatherBlock(texels, w, shape.height, tile * bw + bx, by, block);
                            encodeBlock(format, block, bytes.data() + static_cast<usize>(tile) * kTextureTileBytes + static_cast<usize>(by * bw + bx) * header.blockBytes);
                        }
                    }
                });
                file.seekp(static_cast<std::streamoff>(header.mips[m].offset + static_cast<u64>(tileRow) * bytes.size()));
                file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            };
            // Adds a halved strip to level m; encodes it and goes on when it is full.
            const std::function<void(u32, const FloatImage&)> push = [&](u32 m, const FloatImage& half) {
                Strip& s = strips[m];
                const auto& mip = header.mips[m];
                const u32 stripRows = mip.tiled ? shape.height : mip.height;
                if (s.image.px.empty()) s.image = { mip.width, stripRows, std::vector<f32>(static_cast<usize>(mip.width) * stripRows * 4) };
                std::memcpy(s.image.px.data() + static_cast<usize>(s.filled) * mip.width * 4, half.px.data(), half.px.size() * sizeof(f32));
                s.filled += half.height;
                if (s.filled < stripRows) return;
                s.filled = 0;
                if (!mip.tiled) return writeTail(m);
                writeTiles(m, s.tileRow++, toUnorm(s.image, kind, jobs).data());
                push(m + 1, downsample(s.image, kind, jobs));
            };

            std::vector<u8> texels(static_cast<usize>(width) * shape.height * 4);
            for (u32 y = 0; y < height; y += shape.height)
            {
                parallelRows(jobs, shape.height, [&](u32 b, u32 e) { rows(y + b, y + e, texels.data() + static_cast<usize>(b) * width * 4); });
                writeTiles(0, y / shape.height, texels.data());
                push(1, downsample(toFloat(texels.data(), width, shape.height, kind, jobs), kind, jobs));
            }
            return finishFile(file, header, tmp, out, error);
        }
    }

    bool cookTextureTiled(u32 width, u32 height, TextureKind kind, bool alpha, const TextureRowSource& rows, const std::filesystem::path& out,
                          JobSystem* jobs, std::string* error)
    {
        if (!wantsTiledLayout(width, height))
        {
            if (error) *error = std::format("{} x {} cannot be tiled", width, height);
            return false;
        }
        return cookTiled(width, height, kind, alpha, rows, out, jobs, error);
    }

    std::vector<u8> linearMip(const CookedTextureHeader& header, u32 mip, const u8* data)
    {
        const auto& m = header.mips[mip];
        if (!m.tiled) return std::vector<u8>(data, data + m.size);
        const TextureTileShape shape = textureTileShape(header.blockBytes, header.blockDim);
        const u32 tileRows = shape.height / header.blockDim, tilePitch = shape.width / header.blockDim * header.blockBytes, tilesX = m.width / shape.width;
        std::vector<u8> out(m.size);
        for (u32 r = 0; r < m.rows; ++r)
            for (u32 t = 0; t < tilesX; ++t)
                std::memcpy(out.data() + static_cast<usize>(r) * m.rowPitch + static_cast<usize>(t) * tilePitch,
                            data + (static_cast<usize>(r / tileRows) * tilesX + t) * kTextureTileBytes + static_cast<usize>(r % tileRows) * tilePitch, tilePitch);
        return out;
    }

    std::string checkCutoutFill()
    {
        // A green stripe and a red one on black, in a picture whose sides are no powers of two.
        constexpr u32 w = 37, h = 22;
        std::vector<u8> px(static_cast<usize>(w) * h * 4, 0);
        for (u32 y = 0; y < h; ++y)
        {
            u8* a = px.data() + (y * w + 3) * 4;
            u8* b = px.data() + (y * w + 33) * 4;
            a[1] = 200; a[3] = 255;
            b[0] = 180; b[3] = 130;
        }
        const std::vector<u8> before = px;
        fillCutoutColor(px, w, h);
        for (u32 i = 0; i < w * h; ++i)
        {
            const u8* o = before.data() + i * 4;
            const u8* n = px.data() + i * 4;
            if (n[3] != o[3]) return "the alpha changed";
            if (o[3] >= 128 && std::memcmp(o, n, 3) != 0) return "a solid texel changed";
            if (n[0] + n[1] < 150) return "a hole stayed dark";
        }
        const u8* left = px.data() + 4 * 4;
        if (left[1] < 190 || left[0] > 10) return "a hole does not take the nearest colour";
        std::vector<u8> empty(16, 0);
        fillCutoutColor(empty, 2, 2);  // nothing solid: stays as it is
        return std::ranges::all_of(empty, [](u8 v) { return v == 0; }) ? std::string{} : "an empty picture changed";
    }

    std::string checkTiledCook()
    {
        const std::filesystem::path dir = derivedDataDirectory() / L"SelfTest";
        std::string result;
        for (const TextureKind kind : { TextureKind::Color, TextureKind::Normal })
        {
            constexpr u32 w = 1024, h = 2048;
            std::vector<u8> rgba(static_cast<usize>(w) * h * 4);
            for (usize i = 0; i < rgba.size() / 4; ++i)
            {
                const u32 x = static_cast<u32>(i % w), y = static_cast<u32>(i / w);
                rgba[i * 4 + 0] = static_cast<u8>(x * 7 + y * 3);
                rgba[i * 4 + 1] = static_cast<u8>((x ^ y) * 5);
                rgba[i * 4 + 2] = static_cast<u8>(x / 4 + y / 8);
                rgba[i * 4 + 3] = 255;
            }
            const std::filesystem::path plain = dir / L"plain.achtex", tiled = dir / L"tiled.achtex";
            std::string error;
            const auto source = [&](u32 y0, u32 y1, u8* dst) { std::memcpy(dst, rgba.data() + static_cast<usize>(y0) * w * 4, static_cast<usize>(y1 - y0) * w * 4); };
            CookedTextureHeader a{}, b{};
            if (!cookTexture(rgba.data(), w, h, kind, plain, nullptr, &error) || !cookTiled(w, h, kind, false, source, tiled, nullptr, &error)) result = error;
            else if (!readCookedHeader(plain, a) || !readCookedHeader(tiled, b)) result = "a header does not read back";
            else if (a.mipCount != b.mipCount || a.format != b.format || !b.mips[0].tiled || !b.mips[1].tiled || b.mips[3].tiled) result = "wrong tiled header";
            std::ifstream fa(plain, std::ios::binary), fb(tiled, std::ios::binary);
            for (u32 m = 0; m < a.mipCount && result.empty(); ++m)
            {
                std::vector<u8> da(a.mips[m].size), db(b.mips[m].size);
                fa.seekg(static_cast<std::streamoff>(a.mips[m].offset));
                fa.read(reinterpret_cast<char*>(da.data()), static_cast<std::streamsize>(da.size()));
                fb.seekg(static_cast<std::streamoff>(b.mips[m].offset));
                fb.read(reinterpret_cast<char*>(db.data()), static_cast<std::streamsize>(db.size()));
                if (!fa || !fb || linearMip(b, m, db.data()) != da) result = std::format("mip {} of kind {} differs from the plain cook", m, static_cast<u32>(kind));
                else if (m == 0 && db == da) result = "mip 0 is not stored as tiles";
            }
            fa.close();
            fb.close();
            std::error_code ec;
            std::filesystem::remove(plain, ec);
            std::filesystem::remove(tiled, ec);
            if (!result.empty()) break;
        }
        std::error_code ec;
        std::filesystem::remove(dir, ec);  // only when empty
        return result;
    }

    bool readCookedHeader(const std::filesystem::path& file, CookedTextureHeader& header, u64 base, u64 length)
    {
        const u64 size = storedFileSize(file);
        const bool packed = base != 0;
        if (!packed) length = size;
        if (length < sizeof(header) || length > size || base > size - length || base % kPakMipAlignment) return false;
        if (!readStored(file, base, sizeof(header), &header) || header.magic != kCookedTextureMagic || header.version != kCookedTextureVersion) return false;
        if (header.mipCount == 0 || header.mipCount > kCookedMaxMips || header.width == 0 || header.height == 0) return false;
        const auto fmt = static_cast<DXGI_FORMAT>(header.format);
        const bool bc = isBlockCompressed(fmt);
        if (!bc && fmt != DXGI_FORMAT_R8G8B8A8_UNORM && fmt != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) return false;
        const u32 dim = bc ? 4u : 1u;
        u32 w = header.width, h = header.height;
        if (w > 16384 || h > 16384 || w % dim || h % dim || header.blockDim != dim || header.blockBytes != blockBytesOf(fmt)) return false;
        const auto shape = textureTileShape(header.blockBytes, dim);
        u64 end = sizeof(header);
        for (u32 i = 0; i < header.mipCount; ++i)
        {
            auto& m = header.mips[i];
            if (packed) end = pakMipOffset(end, m.tiled != 0);
            if (m.offset != end || m.width != w || m.height != h || m.rowPitch != ((w + dim - 1) / dim) * header.blockBytes ||
                m.rows != (h + dim - 1) / dim || m.size != m.rowPitch * m.rows || end + m.size > length) return false;
            if (m.tiled && (m.tiled != 1 || !bc || w % shape.width || h % shape.height || (i && !header.mips[i - 1].tiled))) return false;
            end += m.size;
            m.offset += base;
            if (w == 1 && h == 1) return i + 1 == header.mipCount && end == length;
            w = (std::max)(1u, w / 2);
            h = (std::max)(1u, h / 2);
        }
        return false;
    }

    std::filesystem::path derivedDataDirectory()
    {
        static const std::filesystem::path dir = [] {
            wchar_t buf[MAX_PATH]{};
            const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
            std::filesystem::path base = (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf) / L"AcheronEngine"
                                                                  : std::filesystem::current_path();
            return base / L"DerivedDataCache";
        }();
        return dir;
    }

    std::filesystem::path cookedTexturePath(u64 assetId, u64 sourceHash, TextureKind kind)
    {
        return derivedDataDirectory() / L"Textures" /
               std::format("{:016x}_{:016x}_k{}v{}.achtex", assetId, sourceHash, static_cast<u32>(kind), kCookedTextureVersion);
    }

    u64 hashBytes(const void* data, usize size, u64 seed)
    {
        const u8* p = static_cast<const u8*>(data);
        u64 h = seed ^ (size * 0x9E3779B97F4A7C15ull);
        usize i = 0;
        for (; i + 8 <= size; i += 8)
        {
            u64 v;
            std::memcpy(&v, p + i, 8);
            h = (h ^ v) * 0x100000001B3ull;
            h ^= h >> 29;
        }
        for (; i < size; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
        return h;
    }
}

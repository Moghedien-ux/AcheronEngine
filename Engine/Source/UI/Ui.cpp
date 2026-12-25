#include <Acheron/UI/Ui.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace acheron::ui
{
    namespace
    {
        constexpr u32 kSolid = kInvalidIndex;

        u32 fnv(std::string_view s, u32 seed)
        {
            u32 h = seed ^ 2166136261u;
            for (char c : s) { h ^= static_cast<u8>(c); h *= 16777619u; }
            return h ? h : 1;
        }

        // Text before "##" is shown, the full label feeds the id.
        std::string_view display(std::string_view label)
        {
            const auto p = label.find("##");
            return p == std::string_view::npos ? label : label.substr(0, p);
        }

        u32 decodeUtf8(std::string_view s, usize& i)
        {
            const u8 c = static_cast<u8>(s[i]);
            if (c < 0x80) { ++i; return c; }
            u32 cp = 0;
            int extra = 0;
            if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
            else { cp = c & 0x07; extra = 3; }
            ++i;
            for (int k = 0; k < extra && i < s.size(); ++k, ++i) cp = (cp << 6) | (static_cast<u8>(s[i]) & 0x3F);
            return cp;
        }

        void appendUtf8(std::string& out, u32 cp)
        {
            if (cp < 0x80) out.push_back(static_cast<char>(cp));
            else if (cp < 0x800) { out.push_back(static_cast<char>(0xC0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
            else if (cp < 0x10000) { out.push_back(static_cast<char>(0xE0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
            else { out.push_back(static_cast<char>(0xF0 | (cp >> 18))); out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
        }

        usize prevCharStart(const std::string& s, usize i)
        {
            if (i == 0) return 0;
            --i;
            while (i > 0 && (static_cast<u8>(s[i]) & 0xC0) == 0x80) --i;
            return i;
        }

        usize nextCharStart(const std::string& s, usize i)
        {
            if (i >= s.size()) return s.size();
            ++i;
            while (i < s.size() && (static_cast<u8>(s[i]) & 0xC0) == 0x80) ++i;
            return i;
        }

        std::string formatValue(f64 v, bool isInt, const char* fmt)
        {
            if (isInt) return std::format("{}", static_cast<i64>(std::llround(v)));
            try
            {
                return std::vformat(fmt, std::make_format_args(v));
            }
            catch (...)
            {
                return std::format("{:.3f}", v);
            }
        }
    }

    u32 nextCodepoint(std::string_view s, usize& i) { return decodeUtf8(s, i); }

    // =================================================================================
    // DrawList
    // =================================================================================
    void DrawList::clear()
    {
        vertices.clear();
        indices.clear();
        commands.clear();
        clipStack.clear();
    }

    void DrawList::pushClip(const Rect& r, bool intersectWithCurrent)
    {
        clipStack.push_back((intersectWithCurrent && !clipStack.empty()) ? r.intersect(clipStack.back()) : r);
    }

    void DrawList::popClip()
    {
        if (clipStack.size() > 1) clipStack.pop_back();
    }

    void DrawList::ensureCommand()
    {
        const Rect& c = clipStack.back();
        if (commands.empty() || std::memcmp(&commands.back().clip, &c, sizeof(Rect)) != 0)
        {
            commands.push_back({ c, static_cast<u32>(indices.size()), 0 });
        }
    }

    void DrawList::glyphQuad(const Rect& r, Vec2 uv0, Vec2 uv1, u32 color, u32 texture)
    {
        const Rect& c = clipStack.back();
        if (c.w <= 0 || c.h <= 0 || r.right() < c.x || r.x > c.right() || r.bottom() < c.y || r.y > c.bottom()) return;
        ensureCommand();
        const u32 base = static_cast<u32>(vertices.size());
        vertices.push_back({ { r.x, r.y }, uv0, color, texture });
        vertices.push_back({ { r.right(), r.y }, { uv1.x, uv0.y }, color, texture });
        vertices.push_back({ { r.right(), r.bottom() }, uv1, color, texture });
        vertices.push_back({ { r.x, r.bottom() }, { uv0.x, uv1.y }, color, texture });
        indices.insert(indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
        commands.back().indexCount += 6;
    }

    void DrawList::rectFilled(const Rect& r, u32 color)
    {
        if ((color >> 24) == 0) return;
        glyphQuad(r, { 0, 0 }, { 0, 0 }, color, kSolid);
    }

    void DrawList::gradientV(const Rect& r, u32 top, u32 bottom)
    {
        const Rect& c = clipStack.back();
        if (c.w <= 0 || c.h <= 0) return;
        ensureCommand();
        const u32 base = static_cast<u32>(vertices.size());
        vertices.push_back({ { r.x, r.y }, {}, top, kSolid });
        vertices.push_back({ { r.right(), r.y }, {}, top, kSolid });
        vertices.push_back({ { r.right(), r.bottom() }, {}, bottom, kSolid });
        vertices.push_back({ { r.x, r.bottom() }, {}, bottom, kSolid });
        indices.insert(indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
        commands.back().indexCount += 6;
    }

    void DrawList::rect(const Rect& r, u32 color, f32 t)
    {
        rectFilled({ r.x, r.y, r.w, t }, color);
        rectFilled({ r.x, r.bottom() - t, r.w, t }, color);
        rectFilled({ r.x, r.y + t, t, r.h - 2 * t }, color);
        rectFilled({ r.right() - t, r.y + t, t, r.h - 2 * t }, color);
    }

    void DrawList::line(Vec2 a, Vec2 b, u32 color, f32 thickness)
    {
        const Rect& c = clipStack.back();
        if (c.w <= 0 || c.h <= 0) return;
        Vec2 d = b - a;
        const f32 len = d.length();
        if (len < 1e-4f) return;
        d = d / len;
        const Vec2 n{ -d.y * thickness * 0.5f, d.x * thickness * 0.5f };
        ensureCommand();
        const u32 base = static_cast<u32>(vertices.size());
        vertices.push_back({ a + n, {}, color, kSolid });
        vertices.push_back({ b + n, {}, color, kSolid });
        vertices.push_back({ b - n, {}, color, kSolid });
        vertices.push_back({ a - n, {}, color, kSolid });
        indices.insert(indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
        commands.back().indexCount += 6;
    }

    void DrawList::triangle(Vec2 a, Vec2 b, Vec2 c2, u32 color)
    {
        const Rect& c = clipStack.back();
        if (c.w <= 0 || c.h <= 0) return;
        ensureCommand();
        const u32 base = static_cast<u32>(vertices.size());
        vertices.push_back({ a, {}, color, kSolid });
        vertices.push_back({ b, {}, color, kSolid });
        vertices.push_back({ c2, {}, color, kSolid });
        indices.insert(indices.end(), { base, base + 1, base + 2 });
        commands.back().indexCount += 3;
    }

    void DrawList::circleFilled(Vec2 center, f32 radius, u32 color, u32 segments)
    {
        for (u32 i = 0; i < segments; ++i)
        {
            const f32 a0 = kTwoPi * i / segments, a1 = kTwoPi * (i + 1) / segments;
            triangle(center, center + Vec2{ std::cos(a0), std::sin(a0) } * radius, center + Vec2{ std::cos(a1), std::sin(a1) } * radius, color);
        }
    }

    // The outline of a rounded rectangle as vertices, from the right side round.
    void DrawList::ring(const Rect& r, f32 radius, u32 color, u32 n)
    {
        static const auto table = [] {
            std::array<std::array<Vec2, 17>, 17> t{};
            for (u32 a = 1; a < 17; ++a) for (u32 i = 0; i <= a; ++i) t[a][i] = { std::cos(kTwoPi * 0.25f * static_cast<f32>(i) / static_cast<f32>(a)), std::sin(kTwoPi * 0.25f * static_cast<f32>(i) / static_cast<f32>(a)) };
            return t;
        }();
        const f32 q = (std::max)(0.0f, (std::min)(radius, (std::min)(r.w, r.h) * 0.5f));
        const f32 x0 = r.x + q, x1 = r.right() - q, y0 = r.y + q, y1 = r.bottom() - q;
        const auto put = [&](f32 x, f32 y) { vertices.push_back({ { x, y }, {}, color, kSolid }); };
        for (u32 i = 0; i <= n; ++i) put(x1 + table[n][i].x * q, y1 + table[n][i].y * q);
        for (u32 i = 0; i <= n; ++i) put(x0 - table[n][i].y * q, y1 + table[n][i].x * q);
        for (u32 i = 0; i <= n; ++i) put(x0 - table[n][i].x * q, y0 - table[n][i].y * q);
        for (u32 i = 0; i <= n; ++i) put(x1 + table[n][i].y * q, y0 - table[n][i].x * q);
    }

    namespace
    {
        u32 cornerSteps(f32 radius) { return static_cast<u32>(std::clamp(std::ceil(std::sqrt(radius) * 1.6f), 2.0f, 16.0f)); }
        // Between two rings of `n` vertices each, the second right behind the first.
        void strip(std::vector<u32>& indices, u32 first, u32 n)
        {
            for (u32 i = 0; i < n; ++i)
            {
                const u32 j = (i + 1) % n;
                indices.insert(indices.end(), { first + i, first + j, first + n + j, first + i, first + n + j, first + n + i });
            }
        }
    }

    void DrawList::roundedFilled(const Rect& r, f32 radius, u32 color)
    {
        if (radius < 0.75f || r.w < 1.5f || r.h < 1.5f) { rectFilled(r, color); return; }
        const Rect& c = clipStack.back();
        if ((color >> 24) == 0 || c.w <= 0 || c.h <= 0 || r.right() < c.x || r.x > c.right() || r.bottom() < c.y || r.y > c.bottom()) return;
        ensureCommand();
        const u32 base = static_cast<u32>(vertices.size()), steps = cornerSteps(radius), n = (steps + 1) * 4;
        const usize before = indices.size();
        ring(r.shrink(0.5f), radius - 0.5f, color, steps);
        ring(r.shrink(-0.5f), radius + 0.5f, withAlpha(color, 0), steps);
        for (u32 i = 1; i + 1 < n; ++i) indices.insert(indices.end(), { base, base + i, base + i + 1 });
        strip(indices, base, n);
        commands.back().indexCount += static_cast<u32>(indices.size() - before);
    }

    void DrawList::roundedRect(const Rect& r, f32 radius, u32 color, f32 thickness)
    {
        if (radius < 0.75f || r.w < 1.5f || r.h < 1.5f) { if (color >> 24) rect(r, color, thickness); return; }
        const Rect& c = clipStack.back();
        if ((color >> 24) == 0 || c.w <= 0 || c.h <= 0 || r.right() < c.x || r.x > c.right() || r.bottom() < c.y || r.y > c.bottom()) return;
        ensureCommand();
        const u32 base = static_cast<u32>(vertices.size()), steps = cornerSteps(radius), n = (steps + 1) * 4;
        const usize before = indices.size();
        const f32 t = (std::max)(thickness, 1.0f);
        ring(r.shrink(-0.5f), radius + 0.5f, withAlpha(color, 0), steps);
        ring(r.shrink(0.5f), radius - 0.5f, color, steps);
        ring(r.shrink(t - 0.5f), radius - t + 0.5f, color, steps);
        ring(r.shrink(t + 0.5f), radius - t - 0.5f, withAlpha(color, 0), steps);
        for (u32 k = 0; k < 3; ++k) strip(indices, base + k * n, n);
        commands.back().indexCount += static_cast<u32>(indices.size() - before);
    }

    void DrawList::reclip(const Rect& from, const Rect& to)
    {
        for (usize i = commands.size(); i-- > 0 && std::memcmp(&commands[i].clip, &from, sizeof(Rect)) == 0;) commands[i].clip = to;
    }

    void DrawList::image(const Rect& r, u32 texture, Vec2 uv0, Vec2 uv1, u32 tint)
    {
        glyphQuad(r, uv0, uv1, tint, texture);
    }

    // =================================================================================
    // Font (GDI GetGlyphOutline, 8-bit grayscale coverage)
    // =================================================================================
    bool Font::standard(u32 c) noexcept
    {
        return (c >= 32 && c < 127) || (c >= 160 && c < 0x180) || (c >= 0x218 && c < 0x21C) || (c >= 0x2018 && c <= 0x201E) || c == 0x2022 || c == 0x2026 || (c >= 0x2190 && c <= 0x2193) ||
               c == 0x2013 || c == 0x2014 || c == 0x20AC || c == 0x2122 || c == 0x221E;
    }

    bool Font::build(const wchar_t* face, f32 pixelHeight)
    {
        m_face   = face;
        m_pixels = pixelHeight;
        m_glyphs.clear();
        atlas.clear();
        atlasWidth = atlasHeight = 0;
        std::vector<u32> letters;
        for (u32 c = 32; c < 0x2200; ++c) if (standard(c)) letters.push_back(c);
        if (!draw(letters)) return false;
        m_fallback = m_glyphs.contains('?') ? m_glyphs['?'] : Glyph{};
        return true;
    }

    bool Font::add(std::span<const u32> letters)
    {
        std::vector<u32> fresh;
        for (const u32 c : letters) if (!m_glyphs.contains(c) && c > 32) fresh.push_back(c);
        return !fresh.empty() && draw(fresh);
    }

    bool Font::draw(std::span<const u32> letters)
    {
        struct Letter { u32 cp; f32 advance; i32 x, y; u32 w, h; std::vector<u8> bits; };
        std::vector<Letter> made;
        HDC dc = CreateCompatibleDC(nullptr);
        if (!dc) return false;
        // Windows brings typefaces for most scripts; the first one that has a letter draws it.
        const std::array<const wchar_t*, 9> faces{ m_face.c_str(), L"Segoe UI", L"Yu Gothic UI", L"Microsoft YaHei UI", L"Malgun Gothic", L"Leelawadee UI", L"Nirmala UI", L"Segoe UI Symbol", L"Arial" };
        std::array<HFONT, 9> fonts{};
        std::vector<u32> left(letters.begin(), letters.end());
        const MAT2 mat{ { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };
        for (usize f = 0; f < faces.size() && !left.empty(); ++f)
        {
            fonts[f] = CreateFontW(-static_cast<int>(std::lround(m_pixels)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, faces[f]);
            if (!fonts[f]) continue;
            HGDIOBJ old = SelectObject(dc, fonts[f]);
            if (f == 0)
            {
                TEXTMETRICW tm{};
                GetTextMetricsW(dc, &tm);
                m_lineHeight = static_cast<f32>(tm.tmHeight);
                m_ascent     = static_cast<f32>(tm.tmAscent);
            }
            std::vector<u32> missing;
            for (const u32 cp : left)
            {
                if (cp > 0xFFFF) continue;
                const wchar_t c = static_cast<wchar_t>(cp);
                WORD index = 0xFFFF;
                if (GetGlyphIndicesW(dc, &c, 1, &index, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR || index == 0xFFFF) { missing.push_back(cp); continue; }
                GLYPHMETRICS gm{};
                const DWORD size = GetGlyphOutlineW(dc, cp, GGO_GRAY8_BITMAP, &gm, 0, nullptr, &mat);
                if (size == GDI_ERROR) { missing.push_back(cp); continue; }
                Letter l{ cp, static_cast<f32>(gm.gmCellIncX), gm.gmptGlyphOrigin.x, gm.gmptGlyphOrigin.y, 0, 0, {} };
                if (size > 0 && gm.gmBlackBoxX > 0 && gm.gmBlackBoxY > 0)
                {
                    l.w = gm.gmBlackBoxX;
                    l.h = gm.gmBlackBoxY;
                    l.bits.resize(size);
                    GetGlyphOutlineW(dc, cp, GGO_GRAY8_BITMAP, &gm, size, l.bits.data(), &mat);
                }
                made.push_back(std::move(l));
            }
            left.swap(missing);
            SelectObject(dc, old);
        }
        for (HFONT f : fonts) if (f) DeleteObject(f);
        DeleteDC(dc);

        const auto place = [&](const Letter& l) {
            if (m_penX + l.w + 1 >= atlasWidth) { m_penX = 1; m_penY += m_rowHeight + 1; m_rowHeight = 0; }
            if (m_penY + l.h + 1 >= atlasHeight) return false;
            for (u32 y = 0; y < l.h; ++y)
                for (u32 x = 0; x < l.w; ++x)
                    atlas[static_cast<usize>(m_penY + y) * atlasWidth + m_penX + x] = static_cast<u8>((std::min)(255u, l.bits[static_cast<usize>(y) * ((l.w + 3) / 4 * 4) + x] * 255u / 64u));
            Glyph g{};
            g.advance = l.advance;
            g.x0 = static_cast<f32>(l.x);
            g.y0 = m_ascent - static_cast<f32>(l.y);
            g.x1 = g.x0 + static_cast<f32>(l.w);
            g.y1 = g.y0 + static_cast<f32>(l.h);
            g.u0 = static_cast<f32>(m_penX) / static_cast<f32>(atlasWidth);
            g.v0 = static_cast<f32>(m_penY) / static_cast<f32>(atlasHeight);
            g.u1 = static_cast<f32>(m_penX + l.w) / static_cast<f32>(atlasWidth);
            g.v1 = static_cast<f32>(m_penY + l.h) / static_cast<f32>(atlasHeight);
            m_penX += l.w + 1;
            m_rowHeight = (std::max)(m_rowHeight, l.h);
            m_glyphs[l.cp] = g;
            return true; };
        for (const Letter& l : made)
        {
            if (l.w == 0) { Glyph g{}; g.advance = l.advance; m_glyphs[l.cp] = g; continue; }
            while (atlas.empty() || !place(l))
            {
                // Twice as high: the letters that are there stay where they are.
                const u32 before = atlasHeight;
                if (atlasHeight >= 8192) return !m_glyphs.empty();
                if (atlas.empty()) { atlasWidth = m_pixels > 48.0f ? 1024u : 512u; atlasHeight = 256; m_penX = m_penY = 1; m_rowHeight = 0; }
                else atlasHeight *= 2;
                atlas.resize(static_cast<usize>(atlasWidth) * atlasHeight, 0);
                if (before) for (auto& [cp, g] : m_glyphs) { g.v0 *= static_cast<f32>(before) / static_cast<f32>(atlasHeight); g.v1 *= static_cast<f32>(before) / static_cast<f32>(atlasHeight); }
            }
        }
        for (const u32 cp : left) m_glyphs[cp] = m_fallback;  // asked for once is enough
        return !m_glyphs.empty();
    }

    const Glyph& Font::glyph(u32 cp) const
    {
        const auto it = m_glyphs.find(cp);
        return it != m_glyphs.end() ? it->second : m_fallback;
    }

    f32 Font::measure(std::string_view s) const
    {
        f32 w = 0, best = 0;
        for (usize i = 0; i < s.size();)
        {
            const u32 cp = decodeUtf8(s, i);
            if (cp == '\n') { best = (std::max)(best, w); w = 0; continue; }
            w += glyph(cp).advance;
        }
        return (std::max)(best, w);
    }

    usize Font::fitChars(std::string_view s, f32 maxWidth) const
    {
        f32 w = 0;
        usize i = 0;
        while (i < s.size())
        {
            usize next = i;
            const u32 cp = decodeUtf8(s, next);
            w += glyph(cp).advance;
            if (w > maxWidth) break;
            i = next;
        }
        return i;
    }

    // =================================================================================
    // Context: frame & ids
    // =================================================================================
    Context::Context() = default;

    void Context::beginFrame(const platform::InputState& input, f32 width, f32 height, f32 dt)
    {
        m_input  = &input;
        m_width  = width;
        m_height = height;
        m_time  += dt;
        ++m_frame;
        m_main.clear();
        m_overlay.clear();
        m_main.pushClip({ 0, 0, width, height }, false);
        m_overlay.pushClip({ 0, 0, width, height }, false);
        m_list = &m_main;
        m_idStack.assign(1, 0x811C9DC5u);
        m_labels.clear();
        m_lastPlaces.swap(m_places);
        m_places.clear();
        m_panels.clear();
        m_hotId = 0;
        m_activeIdSeen = false;
        m_cursor = platform::CursorShape::Arrow;
        m_tooltip.clear();
        m_last = {};

        m_popupRectsPrev.clear();
        for (const PopupState& p : m_popups) m_popupRectsPrev.emplace_back(p.id, p.rect);
        m_hoverPopup   = 0;
        m_currentPopup = 0;
        for (const auto& [pid, r] : m_popupRectsPrev) if (r.contains(input.mouseX, input.mouseY)) m_hoverPopup = pid;

        // Clicking anywhere outside an open popup closes the popup stack.
        if (!m_popups.empty() && (input.mousePressed[0] || input.mousePressed[1]) && !m_hoverPopup)
        {
            const bool onMenuBar = m_menuBarRect.contains(input.mouseX, input.mouseY);
            if (!onMenuBar)
            {
                m_popups.clear();
                m_openMenu = 0;
            }
        }
    }

    void Context::endFrame()
    {
        if (!m_tooltip.empty())
        {
            const f32 pad = m_style.framePadding * 2;
            const f32 w = m_font->measure(m_tooltip) + pad * 2;
            const f32 h = m_font->lineHeight() + pad * 2;
            f32 x = m_tooltipPos.x + 16, y = m_tooltipPos.y + 20;
            x = (std::min)(x, m_width - w - 4);
            y = (std::min)(y, m_height - h - 4);
            const Rect r{ x, y, w, h };
            m_overlay.rectFilled(r, m_style.tooltipBg);
            m_overlay.rect(r, m_style.border);
            drawText(m_overlay, { x + pad, y + pad }, m_tooltip, m_style.text);
        }

        if (m_activeId != 0 && !m_activeIdSeen) m_activeId = 0;

        // Clicking outside the focused text field commits and drops focus; a field that was
        // not drawn this frame loses focus too.
        if (m_focusId != 0 && ((m_input->mousePressed[0] && !m_focusRect.contains(m_input->mouseX, m_input->mouseY)) || !m_focusSeen))
        {
            m_editCommitId = m_focusSeen ? m_focusId : 0;
            m_focusId = 0;
        }
        m_focusSeen = false;
        if (m_openPopupRequest)
        {
            PopupState p{};
            p.id = m_openPopupRequest;
            p.pos = { m_input->mouseX, m_input->mouseY };
            p.frame = m_frame;
            m_popups.push_back(p);
            m_openPopupRequest = 0;
        }
    }

    u32 Context::id(std::string_view label) const
    {
        const u32 key = fnv(label, m_idStack.back());
        if (m_recordLabels) m_labels.emplace(key, label.starts_with("##") ? label : label.substr(0, label.find("##")));
        return key;
    }
    void Context::mark(std::string_view label, const Rect& r) { if (m_recordLabels && r.w > 0.0f && m_list->clip().contains(r.x + r.w * 0.5f, r.y + r.h * 0.5f)) m_places.insert_or_assign(std::string(label), r); }
    std::optional<Vec2> Context::whereIs(std::string_view label) const
    {
        const auto it = m_lastPlaces.find(std::string(label));
        return it == m_lastPlaces.end() ? std::nullopt : std::optional(Vec2{ it->second.x + it->second.w * 0.5f, it->second.y + it->second.h * 0.5f });
    }
    void Context::focusText(std::string_view label, std::string_view text, bool selected)
    {
        m_focusId    = id(label);
        m_editBuffer = text;
        m_caret      = m_editBuffer.size();
        m_selectAll  = selected;
        m_focusSeen  = true;
    }
    void Context::pushId(std::string_view s) { m_idStack.push_back(fnv(s, m_idStack.back())); }
    void Context::pushId(u64 v)
    {
        char buf[17];
        std::memcpy(buf, &v, 8);
        m_idStack.push_back(fnv(std::string_view(buf, 8), m_idStack.back()));
    }
    void Context::popId() { if (m_idStack.size() > 1) m_idStack.pop_back(); }

    f32& Context::storage(u32 key, f32 def)
    {
        auto [it, inserted] = m_storage.try_emplace(key, def);
        return it->second;
    }

    f32 Context::frameHeight() const noexcept { return std::round(m_font->lineHeight() + m_style.framePadding * 2); }

    bool Context::isHovering(const Rect& r) const
    {
        const f32 mx = m_input->mouseX, my = m_input->mouseY;
        if (!r.contains(mx, my) || !m_list->clip().contains(mx, my)) return false;
        if (m_hoverPopup != 0 && m_currentPopup != m_hoverPopup) return false;
        return true;
    }

    bool Context::behavior(u32 id, const Rect& r, bool& hovered, bool& held, bool allowOverlap)
    {
        if (m_recordLabels) if (const auto l = m_labels.find(id); l != m_labels.end()) mark(l->second, r);
        hovered = isHovering(r) && (m_activeId == 0 || m_activeId == id || allowOverlap);
        if (hovered) m_hotId = id;
        if (hovered && m_input->mousePressed[0])
        {
            m_activeId    = id;
            m_activeStart = { m_input->mouseX, m_input->mouseY };
        }
        bool clicked = false;
        if (m_activeId == id)
        {
            m_activeIdSeen = true;
            if (m_input->mouseReleased[0])
            {
                clicked = isHovering(r);
                m_activeId = 0;
            }
        }
        held = (m_activeId == id) && m_input->mouseDown[0];
        return clicked;
    }

    void Context::setLastItem(u32 id, const Rect& r, bool hovered, bool clicked)
    {
        m_last.id            = id;
        m_last.rect          = r;
        m_last.hovered       = hovered;
        m_last.active        = (m_activeId == id);
        m_last.clicked       = clicked;
        m_last.doubleClicked = hovered && m_input->mouseDoubleClicked[0];
        m_last.rightClicked  = isHovering(r) && m_input->mousePressed[1];
    }

    // =================================================================================
    // Layout
    // =================================================================================
    void Context::beginPanel(std::string_view name, const Rect& rect, bool scrollable, u32 background)
    {
        PanelState p{};
        p.id          = id(name);
        p.rect        = rect;
        p.inner       = rect.shrink(m_style.padding);
        p.scrollable  = scrollable;
        p.savedCursor = m_cursorPos;
        p.scroll      = scrollable ? storage(p.id, 0.0f) : 0.0f;
        if (background) m_list->rectFilled(rect, background);
        m_list->pushClip(rect);
        m_cursorPos   = { p.inner.x, p.inner.y - p.scroll };
        p.startCursor = m_cursorPos;
        p.prevLineY   = m_cursorPos.y;
        m_panels.push_back(p);
        m_sameLine = false;
        pushId(name);
    }

    void Context::endPanel()
    {
        PanelState& p = panel();
        p.contentHeight = m_cursorPos.y - p.startCursor.y;
        if (p.scrollable)
        {
            const f32 maxScroll = (std::max)(0.0f, p.contentHeight - p.inner.h);
            f32& scroll = storage(p.id, 0.0f);
            if (isHovering(p.rect) && m_input->wheel != 0.0f) scroll -= m_input->wheel * frameHeight() * 3.0f;
            if (maxScroll > 0.0f)
            {
                const f32 sw = m_style.scrollbarWidth * 0.5f;
                const Rect track{ p.rect.right() - sw - 2, p.rect.y + 2, sw, p.rect.h - 4 };
                const f32 thumbH = (std::max)(track.h * p.inner.h / p.contentHeight, 20.0f);
                const f32 t = maxScroll > 0 ? scroll / maxScroll : 0.0f;
                const Rect thumb{ track.x, track.y + (track.h - thumbH) * t, sw, thumbH };
                bool hov = false, held = false;
                const u32 sid = p.id ^ 0x5C011u;
                behavior(sid, { track.x - 4, track.y, track.w + 8, track.h }, hov, held);
                if (held)
                {
                    scroll += (m_input->mouseY - m_activeStart.y) * (p.contentHeight / track.h);
                    m_activeStart.y = m_input->mouseY;
                }
                m_list->rectFilled(thumb, (hov || held) ? m_style.buttonHover : m_style.button);
            }
            scroll = std::clamp(scroll, 0.0f, maxScroll);
        }
        m_list->popClip();
        popId();
        m_cursorPos = p.savedCursor;
        m_panels.pop_back();
    }

    bool Context::beginChild(std::string_view name, Vec2 size, bool border)
    {
        const Rect avail = contentRegion();
        const f32 w = size.x > 0 ? size.x : avail.w;
        const f32 h = size.y > 0 ? size.y : (std::max)(avail.h, frameHeight());
        const Rect r = allocate(w, h);
        beginPanel(name, r, true, m_style.frameBg);
        if (border) m_list->rect(r, m_style.border);
        return true;
    }

    void Context::endChild() { endPanel(); }

    Rect Context::contentRegion() const
    {
        const PanelState& p = m_panels.back();
        const f32 x = p.inner.x + p.indent;
        return { x, m_cursorPos.y, p.inner.right() - x, p.inner.bottom() - m_cursorPos.y };
    }

    f32 Context::availableWidth() const
    {
        const PanelState& p = m_panels.back();
        if (m_sameLine) return p.inner.right() - p.right - (p.prevLineRight + (p.sameLineSpacing >= 0 ? p.sameLineSpacing : m_style.itemSpacing));
        return p.inner.right() - p.right - (p.inner.x + p.indent);
    }

    Rect Context::allocate(f32 width, f32 height)
    {
        PanelState& p = panel();
        Rect r{};
        if (m_sameLine)
        {
            r.x = p.prevLineRight + (p.sameLineSpacing >= 0 ? p.sameLineSpacing : m_style.itemSpacing);
            r.y = p.prevLineY;
            m_cursorPos.y = (std::max)(m_cursorPos.y, r.y + height + m_style.itemSpacing);
        }
        else
        {
            r.x = p.inner.x + p.indent;
            r.y = m_cursorPos.y;
            m_cursorPos.y = r.y + height + m_style.itemSpacing;
        }
        r.w = width;
        r.h = height;
        p.prevLineY     = r.y;
        p.prevLineRight = r.right();
        m_sameLine = false;
        return r;
    }

    void Context::sameLine(f32 spacing)
    {
        m_sameLine = true;
        panel().sameLineSpacing = spacing;
    }

    void Context::spacing(f32 amount) { m_cursorPos.y += amount < 0 ? m_style.itemSpacing * 2 : amount; }

    void Context::separator()
    {
        const Rect r = allocate(availableWidth(), 1.0f);
        m_list->rectFilled({ r.x, r.y, r.w, 1 }, m_style.border);
        m_cursorPos.y += m_style.itemSpacing;
    }

    void Context::indent(f32 amount) { panel().indent += amount < 0 ? m_style.indent : amount; }
    void Context::unindent(f32 amount) { panel().indent = (std::max)(0.0f, panel().indent - (amount < 0 ? m_style.indent : amount)); }

    // =================================================================================
    // Text & icons
    // =================================================================================
    void Context::drawText(DrawList& list, Vec2 pos, std::string_view s, u32 color, f32 clipRight, f32 scale)
    {
        f32 x = std::round(pos.x), y = std::round(pos.y);
        const f32 startX = x;
        for (usize i = 0; i < s.size();)
        {
            const u32 cp = decodeUtf8(s, i);
            if (cp == '\n') { x = startX; y += m_font->lineHeight() * scale; continue; }
            const Glyph& g = m_font->glyph(cp);
            if (x + g.advance * scale > clipRight) break;
            if (g.x1 > g.x0)
            {
                list.glyphQuad({ x + g.x0 * scale, y + g.y0 * scale, (g.x1 - g.x0) * scale, (g.y1 - g.y0) * scale }, { g.u0, g.v0 }, { g.u1, g.v1 }, color, m_font->textureSrv);
            }
            x += g.advance * scale;
        }
    }

    void Context::text(std::string_view s, u32 color)
    {
        const f32 w = m_font->measure(s);
        u32 lines = 1;
        for (char c : s) lines += (c == '\n') ? 1 : 0;
        const Rect r = allocate(w, m_font->lineHeight() * lines);
        drawText(*m_list, { r.x, r.y }, s, color ? color : m_style.text);
        setLastItem(0, r, isHovering(r), false);
    }

    void Context::textWrapped(std::string_view s, u32 color)
    {
        const f32 width = availableWidth();
        std::string lines;
        usize lineStart = 0;
        while (!s.empty())
        {
            const usize end = (std::min)(s.find(' '), s.size());
            const std::string_view word = s.substr(0, end);
            s.remove_prefix((std::min)(end + 1, s.size()));
            if (lines.size() > lineStart)
            {
                const std::string longer = lines.substr(lineStart) + " " + std::string(word);
                if (m_font->measure(longer) > width) { lines += '\n'; lineStart = lines.size(); }
                else lines += ' ';
            }
            lines += word;
        }
        text(lines, color);
    }

    void Context::heading(std::string_view s)
    {
        const Rect r = allocate(availableWidth(), m_font->lineHeight() + 2);
        drawText(*m_list, { r.x, r.y }, s, m_style.accent);
        m_list->rectFilled({ r.x, r.bottom(), r.w, 1 }, m_style.accentDim);
        m_cursorPos.y += 2;
    }

    void Context::icon(Icon i, const Rect& r, u32 c)
    {
        DrawList& d = *m_list;
        const Vec2 ctr{ r.x + r.w * 0.5f, r.y + r.h * 0.5f };
        const f32 s = (std::min)(r.w, r.h) * 0.5f;
        switch (i)
        {
            case Icon::Play: d.triangle({ ctr.x - s * 0.55f, ctr.y - s * 0.7f }, { ctr.x + s * 0.7f, ctr.y }, { ctr.x - s * 0.55f, ctr.y + s * 0.7f }, c); break;
            case Icon::Pause:
                d.rectFilled({ ctr.x - s * 0.55f, ctr.y - s * 0.6f, s * 0.35f, s * 1.2f }, c);
                d.rectFilled({ ctr.x + s * 0.2f, ctr.y - s * 0.6f, s * 0.35f, s * 1.2f }, c);
                break;
            case Icon::Stop: d.rectFilled({ ctr.x - s * 0.55f, ctr.y - s * 0.55f, s * 1.1f, s * 1.1f }, c); break;
            case Icon::ArrowRight: d.triangle({ ctr.x - s * 0.3f, ctr.y - s * 0.5f }, { ctr.x + s * 0.4f, ctr.y }, { ctr.x - s * 0.3f, ctr.y + s * 0.5f }, c); break;
            case Icon::ArrowDown: d.triangle({ ctr.x - s * 0.5f, ctr.y - s * 0.3f }, { ctr.x + s * 0.5f, ctr.y - s * 0.3f }, { ctr.x, ctr.y + s * 0.4f }, c); break;
            case Icon::Check:
                d.line({ ctr.x - s * 0.6f, ctr.y }, { ctr.x - s * 0.15f, ctr.y + s * 0.5f }, c, 2.0f);
                d.line({ ctr.x - s * 0.15f, ctr.y + s * 0.5f }, { ctr.x + s * 0.65f, ctr.y - s * 0.55f }, c, 2.0f);
                break;
            case Icon::Plus:
                d.rectFilled({ ctr.x - s * 0.6f, ctr.y - 1, s * 1.2f, 2 }, c);
                d.rectFilled({ ctr.x - 1, ctr.y - s * 0.6f, 2, s * 1.2f }, c);
                break;
            case Icon::Cross:
                d.line({ ctr.x - s * 0.5f, ctr.y - s * 0.5f }, { ctr.x + s * 0.5f, ctr.y + s * 0.5f }, c, 1.6f);
                d.line({ ctr.x + s * 0.5f, ctr.y - s * 0.5f }, { ctr.x - s * 0.5f, ctr.y + s * 0.5f }, c, 1.6f);
                break;
            case Icon::Cube:
                d.rect({ ctr.x - s * 0.55f, ctr.y - s * 0.55f, s * 1.1f, s * 1.1f }, c, 1.2f);
                d.line({ ctr.x - s * 0.55f, ctr.y - s * 0.55f }, { ctr.x - s * 0.2f, ctr.y - s * 0.85f }, c);
                d.line({ ctr.x + s * 0.55f, ctr.y - s * 0.55f }, { ctr.x + s * 0.85f, ctr.y - s * 0.85f }, c);
                d.line({ ctr.x - s * 0.2f, ctr.y - s * 0.85f }, { ctr.x + s * 0.85f, ctr.y - s * 0.85f }, c);
                break;
            case Icon::Light:
                d.circleFilled(ctr, s * 0.38f, c, 12);
                for (int k = 0; k < 8; ++k)
                {
                    const f32 a = kTwoPi * k / 8.0f;
                    d.line({ ctr.x + std::cos(a) * s * 0.55f, ctr.y + std::sin(a) * s * 0.55f }, { ctr.x + std::cos(a) * s * 0.85f, ctr.y + std::sin(a) * s * 0.85f }, c);
                }
                break;
            case Icon::Camera:
                d.rectFilled({ ctr.x - s * 0.7f, ctr.y - s * 0.4f, s * 1.0f, s * 0.8f }, c);
                d.triangle({ ctr.x + s * 0.3f, ctr.y }, { ctr.x + s * 0.8f, ctr.y - s * 0.4f }, { ctr.x + s * 0.8f, ctr.y + s * 0.4f }, c);
                break;
            case Icon::Folder:
                d.rectFilled({ ctr.x - s * 0.75f, ctr.y - s * 0.45f, s * 0.6f, s * 0.2f }, c);
                d.rectFilled({ ctr.x - s * 0.75f, ctr.y - s * 0.3f, s * 1.5f, s * 0.9f }, c);
                break;
            case Icon::Eye:
                d.line({ ctr.x - s * 0.8f, ctr.y }, { ctr.x, ctr.y - s * 0.5f }, c, 1.4f);
                d.line({ ctr.x, ctr.y - s * 0.5f }, { ctr.x + s * 0.8f, ctr.y }, c, 1.4f);
                d.line({ ctr.x - s * 0.8f, ctr.y }, { ctr.x, ctr.y + s * 0.5f }, c, 1.4f);
                d.line({ ctr.x, ctr.y + s * 0.5f }, { ctr.x + s * 0.8f, ctr.y }, c, 1.4f);
                d.circleFilled(ctr, s * 0.22f, c, 10);
                break;
            case Icon::Lock:
                d.rectFilled({ ctr.x - s * 0.5f, ctr.y - s * 0.05f, s, s * 0.7f }, c);
                d.line({ ctr.x - s * 0.3f, ctr.y }, { ctr.x - s * 0.3f, ctr.y - s * 0.55f }, c, 1.6f);
                d.line({ ctr.x + s * 0.3f, ctr.y }, { ctr.x + s * 0.3f, ctr.y - s * 0.55f }, c, 1.6f);
                d.line({ ctr.x - s * 0.3f, ctr.y - s * 0.55f }, { ctr.x + s * 0.3f, ctr.y - s * 0.55f }, c, 1.6f);
                break;
            case Icon::Translate:
                d.line({ ctr.x - s * 0.8f, ctr.y }, { ctr.x + s * 0.8f, ctr.y }, c, 1.6f);
                d.line({ ctr.x, ctr.y - s * 0.8f }, { ctr.x, ctr.y + s * 0.8f }, c, 1.6f);
                d.triangle({ ctr.x + s * 0.85f, ctr.y }, { ctr.x + s * 0.5f, ctr.y - s * 0.25f }, { ctr.x + s * 0.5f, ctr.y + s * 0.25f }, c);
                d.triangle({ ctr.x, ctr.y - s * 0.85f }, { ctr.x + s * 0.25f, ctr.y - s * 0.5f }, { ctr.x - s * 0.25f, ctr.y - s * 0.5f }, c);
                break;
            case Icon::Rotate:
                for (int k = 0; k < 14; ++k)
                {
                    const f32 a0 = 0.5f + k * 0.38f, a1 = a0 + 0.38f;
                    d.line({ ctr.x + std::cos(a0) * s * 0.7f, ctr.y + std::sin(a0) * s * 0.7f }, { ctr.x + std::cos(a1) * s * 0.7f, ctr.y + std::sin(a1) * s * 0.7f }, c, 1.6f);
                }
                d.triangle({ ctr.x + s * 0.75f, ctr.y - s * 0.05f }, { ctr.x + s * 0.45f, ctr.y - s * 0.45f }, { ctr.x + s * 1.0f, ctr.y - s * 0.45f }, c);
                break;
            case Icon::Scale:
                d.rect({ ctr.x - s * 0.7f, ctr.y - s * 0.1f, s * 0.8f, s * 0.8f }, c, 1.4f);
                d.line({ ctr.x - s * 0.1f, ctr.y + s * 0.1f }, { ctr.x + s * 0.7f, ctr.y - s * 0.7f }, c, 1.4f);
                d.rectFilled({ ctr.x + s * 0.35f, ctr.y - s * 0.75f, s * 0.4f, s * 0.4f }, c);
                break;
        }
    }

    // =================================================================================
    // Basic widgets
    // =================================================================================
    bool Context::button(std::string_view label, Vec2 size)
    {
        const std::string_view text = display(label);
        const f32 w = size.x > 0 ? size.x : m_font->measure(text) + m_style.framePadding * 4;
        const f32 h = size.y > 0 ? size.y : frameHeight();
        const Rect r = allocate(w, h);
        const u32 bid = id(label);
        bool hovered, held;
        const bool clicked = behavior(bid, r, hovered, held);
        m_list->rectFilled(r, held ? m_style.buttonActive : (hovered ? m_style.buttonHover : m_style.button));
        m_list->rect(r, m_style.border);
        const f32 tw = m_font->measure(text);
        drawText(*m_list, { r.x + (r.w - tw) * 0.5f, r.y + (r.h - m_font->lineHeight()) * 0.5f }, text, m_style.text);
        setLastItem(bid, r, hovered, clicked);
        return clicked;
    }

    bool Context::iconButton(std::string_view idStr, Icon ic, bool active, std::string_view tip, f32 size)
    {
        const f32 s = size > 0 ? size : frameHeight();
        const Rect r = allocate(s, s);
        const u32 bid = id(idStr);
        bool hovered, held;
        const bool clicked = behavior(bid, r, hovered, held);
        const u32 bg = active ? m_style.accentDim : (held ? m_style.buttonActive : (hovered ? m_style.buttonHover : m_style.button));
        m_list->rectFilled(r, bg);
        m_list->rect(r, m_style.border);
        icon(ic, r.shrink(s * 0.2f), active ? rgba(255, 255, 255) : m_style.text);
        setLastItem(bid, r, hovered, clicked);
        if (!tip.empty()) tooltip(tip);
        return clicked;
    }

    void Context::propertyLabel(std::string_view label)
    {
        const f32 lw = std::round(availableWidth() * m_style.labelWidthRatio);
        const Rect r = allocate(lw, frameHeight());
        m_list->pushClip(r);
        drawText(*m_list, { r.x, r.y + (r.h - m_font->lineHeight()) * 0.5f }, display(label), m_style.text);
        m_list->popClip();
        sameLine(0);
    }

    bool Context::checkbox(std::string_view label, bool& v)
    {
        const std::string_view text = display(label);
        if (!text.empty()) propertyLabel(label);
        const f32 s = frameHeight();
        const Rect r = allocate(s, s);
        const u32 cid = id(label);
        bool hovered, held;
        const bool clicked = behavior(cid, r, hovered, held);
        if (clicked) v = !v;
        m_list->rectFilled(r, hovered ? m_style.frameHover : m_style.frameBg);
        m_list->rect(r, m_style.border);
        if (v) icon(Icon::Check, r.shrink(s * 0.18f), m_style.checkMark);
        setLastItem(cid, r, hovered, clicked);
        return clicked;
    }

    bool Context::textEdit(u32 tid, const Rect& r, std::string& value, bool selectAllOnFocus)
    {
        bool hovered, held;
        const bool clicked = behavior(tid, r, hovered, held);
        if (hovered) m_cursor = platform::CursorShape::TextBeam;
        bool committed = false;

        if (m_focusId != tid && m_editCommitId == tid)
        {
            committed = (value != m_editBuffer);
            value = m_editBuffer;
            m_editCommitId = 0;
        }
        if ((clicked || (m_input->mousePressed[0] && hovered)) && m_focusId != tid)
        {
            m_focusId    = tid;
            m_editBuffer = value;
            m_caret      = m_editBuffer.size();
            m_selectAll  = selectAllOnFocus;
        }

        const bool focused = (m_focusId == tid);
        if (focused)
        {
            m_focusRect = r;
            m_focusSeen = true;
            const auto& in = *m_input;
            for (u32 ch : in.chars)
            {
                if (in.ctrl) continue;
                if (m_selectAll) { m_editBuffer.clear(); m_caret = 0; m_selectAll = false; }
                std::string enc;
                appendUtf8(enc, ch);
                m_editBuffer.insert(m_caret, enc);
                m_caret += enc.size();
            }
            if (in.pressed(VK_BACK))
            {
                if (m_selectAll) { m_editBuffer.clear(); m_caret = 0; m_selectAll = false; }
                else if (m_caret > 0) { const usize p = prevCharStart(m_editBuffer, m_caret); m_editBuffer.erase(p, m_caret - p); m_caret = p; }
            }
            if (in.pressed(VK_DELETE))
            {
                if (m_selectAll) { m_editBuffer.clear(); m_caret = 0; m_selectAll = false; }
                else if (m_caret < m_editBuffer.size()) m_editBuffer.erase(m_caret, nextCharStart(m_editBuffer, m_caret) - m_caret);
            }
            if (in.pressed(VK_LEFT)) { m_caret = prevCharStart(m_editBuffer, m_caret); m_selectAll = false; }
            if (in.pressed(VK_RIGHT)) { m_caret = nextCharStart(m_editBuffer, m_caret); m_selectAll = false; }
            if (in.pressed(VK_HOME)) { m_caret = 0; m_selectAll = false; }
            if (in.pressed(VK_END)) { m_caret = m_editBuffer.size(); m_selectAll = false; }
            if (in.ctrl && in.pressed('A')) m_selectAll = true;
            if (in.ctrl && in.pressed('C')) platform::AppWindow::setClipboardText(m_editBuffer);
            if (in.ctrl && in.pressed('V'))
            {
                if (m_selectAll) { m_editBuffer.clear(); m_caret = 0; m_selectAll = false; }
                const std::string clip = platform::AppWindow::clipboardText();
                m_editBuffer.insert(m_caret, clip);
                m_caret += clip.size();
            }
            if (in.pressed(VK_RETURN) || in.pressed(VK_TAB))
            {
                committed = (value != m_editBuffer);
                value = m_editBuffer;
                m_focusId = 0;
            }
            if (in.pressed(VK_ESCAPE)) m_focusId = 0;
        }

        m_list->rectFilled(r, focused ? m_style.frameBg : (hovered ? m_style.frameHover : m_style.frameBg));
        m_list->rect(r, focused ? m_style.accentDim : m_style.border);
        const std::string& shown = focused ? m_editBuffer : value;
        const f32 tx = r.x + m_style.framePadding, ty = r.y + (r.h - m_font->lineHeight()) * 0.5f;
        m_list->pushClip(r.shrink(1));
        if (focused && m_selectAll && !shown.empty())
        {
            m_list->rectFilled({ tx, ty, m_font->measure(shown), m_font->lineHeight() }, m_style.selection);
        }
        // Scroll long text so the caret stays visible.
        f32 offset = 0.0f;
        if (focused)
        {
            const f32 caretX = m_font->measure(std::string_view(m_editBuffer).substr(0, m_caret));
            offset = (std::max)(0.0f, caretX - (r.w - m_style.framePadding * 3));
            if (std::fmod(m_time, 1.0f) < 0.6f) m_list->rectFilled({ tx + caretX - offset, ty, 1.0f, m_font->lineHeight() }, m_style.text);
        }
        drawText(*m_list, { tx - offset, ty }, shown, m_style.text);
        m_list->popClip();
        setLastItem(tid, r, hovered, clicked);
        return committed;
    }

    bool Context::inputText(std::string_view label, std::string& v, bool full)
    {
        if (!full && !display(label).empty()) propertyLabel(label);
        const Rect r = allocate(availableWidth(), frameHeight());
        return textEdit(id(label), r, v, true);
    }

    bool Context::searchText(std::string_view label, std::string& v, bool full)
    {
        const std::string before = v;
        (void)inputText(label, v, full);
        if (m_focusId == id(label)) v = m_editBuffer;
        return v != before;
    }

    bool Context::dragScalar(u32 did, const Rect& r, f64& value, f32 speed, f64 mn, f64 mx, bool isInt, const char* fmt, u32 accent)
    {
        // Double-click (or Ctrl+click) switches to typed entry.
        if (m_editingId == did)
        {
            std::string text = formatValue(value, isInt, fmt);
            const bool committed = textEdit(did, r, text, true);
            if (committed)
            {
                m_editingId = 0;
                f64 parsed = value;
                const char* b = text.data();
                if (std::from_chars(b, b + text.size(), parsed).ec == std::errc())
                {
                    if (mn < mx) parsed = std::clamp(parsed, mn, mx);
                    if (parsed != value) { value = parsed; return true; }
                }
                return false;
            }
            if (m_focusId != did && m_editCommitId != did) m_editingId = 0;  // cancelled
            return false;
        }

        bool hovered, held;
        const bool clicked = behavior(did, r, hovered, held);
        if (hovered || held) m_cursor = platform::CursorShape::ResizeEW;
        bool changed = false;
        if (hovered && m_input->mousePressed[0])
        {
            m_dragValueStart = value;
            m_dragAccum = 0.0f;
            if (m_input->ctrl)
            {
                m_editingId = did;
                m_focusId = did;
                m_editBuffer = formatValue(value, isInt, fmt);
                m_caret = m_editBuffer.size();
                m_selectAll = true;
            }
        }
        if (held && m_editingId != did)
        {
            f32 mult = m_input->shift ? 10.0f : (m_input->alt ? 0.1f : 1.0f);
            const f64 nv = m_dragValueStart + static_cast<f64>((m_input->mouseX - m_activeStart.x) * speed * mult);
            f64 v = isInt ? std::round(nv) : nv;
            if (mn < mx) v = std::clamp(v, mn, mx);
            if (v != value) { value = v; changed = true; }
        }
        if (hovered && m_input->mouseDoubleClicked[0])
        {
            m_editingId = did;
            m_focusId = did;
            m_editBuffer = formatValue(m_dragValueStart, isInt, fmt);
            m_caret = m_editBuffer.size();
            m_selectAll = true;
            if (value != m_dragValueStart) { value = m_dragValueStart; changed = true; }
        }

        m_list->rectFilled(r, held ? m_style.frameHover : (hovered ? m_style.frameHover : m_style.frameBg));
        if (accent) m_list->rectFilled({ r.x, r.y, 3, r.h }, accent);
        m_list->rect(r, m_style.border);
        const std::string s = formatValue(value, isInt, fmt);
        const f32 tw = m_font->measure(s);
        m_list->pushClip(r);
        drawText(*m_list, { r.x + (r.w - tw) * 0.5f, r.y + (r.h - m_font->lineHeight()) * 0.5f }, s, m_style.text);
        m_list->popClip();
        setLastItem(did, r, hovered, clicked);
        return changed;
    }

    bool Context::dragFloat(std::string_view label, f32& v, f32 speed, f32 mn, f32 mx, const char* fmt)
    {
        if (!display(label).empty()) propertyLabel(label);
        const Rect r = allocate(availableWidth(), frameHeight());
        f64 d = v;
        const bool c = dragScalar(id(label), r, d, speed, mn, mx, false, fmt, 0);
        if (c) v = static_cast<f32>(d);
        return c;
    }

    bool Context::dragInt(std::string_view label, i32& v, f32 speed, i32 mn, i32 mx)
    {
        if (!display(label).empty()) propertyLabel(label);
        const Rect r = allocate(availableWidth(), frameHeight());
        f64 d = v;
        const bool c = dragScalar(id(label), r, d, speed, mn, mx, true, "{}", 0);
        if (c) v = static_cast<i32>(d);
        return c;
    }

    bool Context::dragFloat3(std::string_view label, Vec3& v, f32 speed, f32 mn, f32 mx)
    {
        if (!display(label).empty()) propertyLabel(label);
        const f32 total = availableWidth();
        const f32 gap = 3.0f;
        const f32 w = std::floor((total - gap * 2) / 3.0f);
        const Rect row = allocate(total, frameHeight());
        bool changed = false;
        const u32 accents[3] = { m_style.axisX, m_style.axisY, m_style.axisZ };
        pushId(label);
        for (int i = 0; i < 3; ++i)
        {
            const Rect r{ row.x + (w + gap) * i, row.y, i == 2 ? row.right() - (row.x + (w + gap) * 2) : w, row.h };
            if (m_recordLabels) mark(std::format("{}.{}", display(label), "xyz"[i]), r);
            f64 d = v[i];
            if (dragScalar(id(i == 0 ? "x" : (i == 1 ? "y" : "z")), r, d, speed, mn, mx, false, "{:.3f}", accents[i]))
            {
                v[i] = static_cast<f32>(d);
                changed = true;
            }
        }
        popId();
        return changed;
    }

    bool Context::dragDouble3(std::string_view label, DVec3& v, f32 speed, f32 mn, f32 mx)
    {
        if (!display(label).empty()) propertyLabel(label);
        const f32 total = availableWidth();
        const f32 gap = 3.0f;
        const f32 w = std::floor((total - gap * 2) / 3.0f);
        const Rect row = allocate(total, frameHeight());
        bool changed = false;
        const u32 accents[3] = { m_style.axisX, m_style.axisY, m_style.axisZ };
        pushId(label);
        for (int i = 0; i < 3; ++i)
        {
            const Rect r{ row.x + (w + gap) * i, row.y, i == 2 ? row.right() - (row.x + (w + gap) * 2) : w, row.h };
            if (dragScalar(id(i == 0 ? "x" : (i == 1 ? "y" : "z")), r, v[i], speed, mn, mx, false, "{:.3f}", accents[i])) changed = true;
        }
        popId();
        return changed;
    }

    bool Context::sliderFloat(std::string_view label, f32& v, f32 mn, f32 mx, u32 decimals)
    {
        if (!display(label).empty()) propertyLabel(label);
        const Rect r = allocate(availableWidth(), frameHeight());
        const u32 sid = id(label);
        bool hovered, held;
        const bool clicked = behavior(sid, r, hovered, held);
        bool changed = false;
        if (held && mx > mn)
        {
            const f32 t = std::clamp((m_input->mouseX - r.x) / r.w, 0.0f, 1.0f);
            const f32 nv = mn + (mx - mn) * t;
            if (nv != v) { v = nv; changed = true; }
        }
        m_list->rectFilled(r, hovered ? m_style.frameHover : m_style.frameBg);
        const f32 t = mx > mn ? std::clamp((v - mn) / (mx - mn), 0.0f, 1.0f) : 0.0f;
        m_list->rectFilled({ r.x, r.y, r.w * t, r.h }, m_style.accentDim);
        m_list->rect(r, m_style.border);
        const std::string s = std::format("{:.{}f}", v, decimals);
        drawText(*m_list, { r.x + (r.w - m_font->measure(s)) * 0.5f, r.y + (r.h - m_font->lineHeight()) * 0.5f }, s, m_style.text);
        setLastItem(sid, r, hovered, clicked);
        return changed;
    }

    bool Context::colorEdit(std::string_view label, Vec3& c)
    {
        if (!display(label).empty()) propertyLabel(label);
        const f32 h = frameHeight();
        const f32 total = availableWidth();
        const Rect row = allocate(total, h);
        const Rect swatch{ row.x, row.y, h * 1.6f, h };
        auto to8 = [](f32 x) { return static_cast<u32>(std::clamp(x, 0.0f, 1.0f) * 255.0f + 0.5f); };
        m_list->rectFilled(swatch, rgba(to8(c.x), to8(c.y), to8(c.z)));
        m_list->rect(swatch, m_style.border);
        bool changed = false;
        const f32 gap = 3.0f;
        const f32 rest = row.right() - swatch.right() - gap;
        const f32 w = std::floor((rest - gap * 2) / 3.0f);
        const u32 accents[3] = { m_style.axisX, m_style.axisY, m_style.axisZ };
        pushId(label);
        for (int i = 0; i < 3; ++i)
        {
            const Rect r{ swatch.right() + gap + (w + gap) * i, row.y, i == 2 ? row.right() - (swatch.right() + gap + (w + gap) * 2) : w, h };
            f64 d = c[i];
            if (dragScalar(id(i == 0 ? "r" : (i == 1 ? "g" : "b")), r, d, 0.004f, 0.0, 1.0, false, "{:.3f}", accents[i]))
            {
                c[i] = static_cast<f32>(d);
                changed = true;
            }
        }
        popId();
        return changed;
    }

    bool Context::selectable(std::string_view label, bool selected, f32 height, bool fullWidth)
    {
        const std::string_view text = display(label);
        const f32 h = height > 0 ? height : frameHeight();
        const f32 w = fullWidth ? availableWidth() : m_font->measure(text) + m_style.framePadding * 2;
        const Rect r = allocate(w, h);
        const u32 sid = id(label);
        bool hovered, held;
        const bool clicked = behavior(sid, r, hovered, held);
        if (selected) m_list->rectFilled(r, m_style.selection);
        else if (hovered) m_list->rectFilled(r, m_style.selectionHover);
        m_list->pushClip(r);
        drawText(*m_list, { r.x + m_style.framePadding, r.y + (h - m_font->lineHeight()) * 0.5f }, text, m_style.text);
        m_list->popClip();
        setLastItem(sid, r, hovered, clicked);
        return clicked;
    }

    bool Context::treeNode(std::string_view label, u32 nodeId, bool selected, bool leaf, bool& clicked, bool defaultOpen, Icon ic)
    {
        const f32 h = frameHeight();
        const f32 baseX = panel().inner.x;
        const Rect row = allocate(availableWidth(), h);
        const Rect full{ baseX, row.y, panel().inner.right() - baseX, h };
        mark(display(label), full);
        f32& open = storage(nodeId, defaultOpen ? 1.0f : 0.0f);

        const Rect arrow{ row.x, row.y, h, h };
        bool hovered, held;
        clicked = behavior(nodeId, full, hovered, held);
        bool arrowHit = false;
        if (!leaf && clicked && arrow.contains(m_input->mouseX, m_input->mouseY)) { open = open > 0 ? 0.0f : 1.0f; arrowHit = true; clicked = false; }
        if (!leaf && hovered && m_input->mouseDoubleClicked[0]) open = open > 0 ? 0.0f : 1.0f;
        (void)arrowHit;

        if (selected) m_list->rectFilled(full, m_style.selection);
        else if (hovered) m_list->rectFilled(full, m_style.selectionHover);
        if (!leaf) icon(open > 0 ? Icon::ArrowDown : Icon::ArrowRight, arrow.shrink(h * 0.22f), m_style.textDim);
        const Rect iconRect{ arrow.right(), row.y, h, h };
        icon(ic, iconRect.shrink(h * 0.24f), selected ? rgba(255, 255, 255) : m_style.textDim);
        m_list->pushClip(full);
        drawText(*m_list, { iconRect.right() + 2, row.y + (h - m_font->lineHeight()) * 0.5f }, display(label), m_style.text);
        m_list->popClip();
        setLastItem(nodeId, full, hovered, clicked);

        const bool isOpen = !leaf && open > 0;
        if (isOpen) indent();
        return isOpen;
    }

    void Context::treePop() { unindent(); }

    bool Context::collapsingHeader(std::string_view label, bool defaultOpen, bool* removeRequested)
    {
        const f32 h = frameHeight() + 2;
        const Rect r = allocate(availableWidth(), h);
        const u32 hid = id(label);
        f32& open = storage(hid, defaultOpen ? 1.0f : 0.0f);
        bool hovered, held;
        const Rect hit{ r.x, r.y, removeRequested ? r.w - h : r.w, r.h };
        if (behavior(hid, hit, hovered, held)) open = open > 0 ? 0.0f : 1.0f;
        m_list->gradientV(r, hovered ? m_style.buttonHover : m_style.button, m_style.buttonActive);
        m_list->rect(r, m_style.border);
        icon(open > 0 ? Icon::ArrowDown : Icon::ArrowRight, Rect{ r.x, r.y, h, h }.shrink(h * 0.25f), m_style.text);
        drawText(*m_list, { r.x + h, r.y + (h - m_font->lineHeight()) * 0.5f }, display(label), m_style.text);
        setLastItem(hid, r, hovered, false);
        if (removeRequested)
        {
            const Rect x{ r.right() - h, r.y, h, h };
            bool xh, xd;
            if (behavior(hid ^ 0xDE1u, x, xh, xd)) *removeRequested = true;
            icon(Icon::Cross, x.shrink(h * 0.3f), xh ? m_style.accent : m_style.textDim);
            if (xh)
            {
                m_tooltip    = "Remove component";
                m_tooltipPos = { m_input->mouseX, m_input->mouseY };
            }
        }
        return open > 0;
    }

    void Context::image(u32 texture, Vec2 size, Vec2 uv0, Vec2 uv1)
    {
        const Rect r = allocate(size.x, size.y);
        m_list->image(r, texture, uv0, uv1);
        setLastItem(0, r, isHovering(r), false);
    }

    void Context::progressBar(f32 fraction, std::string_view overlay)
    {
        const Rect r = allocate(availableWidth(), frameHeight());
        m_list->rectFilled(r, m_style.frameBg);
        m_list->rectFilled({ r.x, r.y, r.w * std::clamp(fraction, 0.0f, 1.0f), r.h }, m_style.accentDim);
        m_list->rect(r, m_style.border);
        if (!overlay.empty()) drawText(*m_list, { r.x + (r.w - m_font->measure(overlay)) * 0.5f, r.y + (r.h - m_font->lineHeight()) * 0.5f }, overlay, m_style.text);
    }

    void Context::plotLines(std::string_view label, std::span<const f32> values, f32 mn, f32 mx, f32 height)
    {
        const Rect r = allocate(availableWidth(), height);
        m_list->rectFilled(r, m_style.frameBg);
        m_list->rect(r, m_style.border);
        if (values.size() >= 2 && mx > mn)
        {
            const f32 dx = r.w / static_cast<f32>(values.size() - 1);
            for (usize i = 1; i < values.size(); ++i)
            {
                const f32 a = 1.0f - std::clamp((values[i - 1] - mn) / (mx - mn), 0.0f, 1.0f);
                const f32 b = 1.0f - std::clamp((values[i] - mn) / (mx - mn), 0.0f, 1.0f);
                m_list->line({ r.x + dx * (i - 1), r.y + a * r.h }, { r.x + dx * i, r.y + b * r.h }, m_style.accent, 1.5f);
            }
        }
        drawText(*m_list, { r.x + 4, r.y + 2 }, label, m_style.textDim);
    }

    bool Context::combo(std::string_view label, i32& current, std::span<const std::string> items)
    {
        if (!display(label).empty()) propertyLabel(label);
        const Rect r = allocate(availableWidth(), frameHeight());
        const u32 cid = id(label);
        bool hovered, held;
        if (behavior(cid, r, hovered, held))
        {
            PopupState p{};
            p.id = cid;
            p.pos = { r.x, r.bottom() };
            p.frame = m_frame;
            m_popups.clear();
            m_popups.push_back(p);
            storage(cid ^ 0xC0B0u, 0.0f) = r.w;
        }
        m_list->rectFilled(r, hovered ? m_style.frameHover : m_style.frameBg);
        m_list->rect(r, m_style.border);
        const std::string_view preview = (current >= 0 && current < static_cast<i32>(items.size())) ? std::string_view(items[static_cast<usize>(current)]) : "";
        m_list->pushClip(r);
        drawText(*m_list, { r.x + m_style.framePadding, r.y + (r.h - m_font->lineHeight()) * 0.5f }, preview, m_style.text);
        m_list->popClip();
        icon(Icon::ArrowDown, Rect{ r.right() - r.h, r.y, r.h, r.h }.shrink(r.h * 0.3f), m_style.textDim);
        setLastItem(cid, r, hovered, false);

        bool changed = false;
        if (beginPopup(std::to_string(cid), storage(cid ^ 0xC0B0u, r.w)))
        {
            for (usize i = 0; i < items.size(); ++i)
            {
                pushId(static_cast<u64>(i));
                if (selectable(items[i], static_cast<i32>(i) == current))
                {
                    current = static_cast<i32>(i);
                    changed = true;
                    closeCurrentPopup();
                }
                popId();
            }
            endPopup();
        }
        return changed;
    }

    // =================================================================================
    // Containers
    // =================================================================================
    bool Context::tabBar(std::string_view tid, std::span<const std::string> tabs, i32& active)
    {
        pushId(tid);
        const f32 h = frameHeight();
        bool changed = false;
        // Too many for the width (T21.7): first they move closer, then the short names are used, then there are more rows (T25.10).
        const auto first = [](std::string_view t) { return t.substr(0, t.find('|')); };
        const auto second = [](std::string_view t) { return t.substr(t.find('|') + 1); };  // the whole when there is only one
        const f32 n = static_cast<f32>((std::max)(tabs.size(), usize{ 1 })), space = availableWidth() - (n - 1.0f);
        f32 names = 0.0f, shorter = 0.0f;
        for (const std::string& t : tabs) { names += m_font->measure(first(t)); shorter += m_font->measure(second(t)); }
        const f32 tight = m_style.framePadding * 0.75f;
        const bool more = shorter + 2.0f * n * tight > space, brief = names + 2.0f * n * tight > space;
        if (brief) names = shorter;
        const f32 side = more ? m_style.framePadding * 1.5f : std::clamp((space - names) / (2.0f * n), tight, m_style.framePadding * 3.0f);
        const auto widthOf = [&](const std::string& t) { return (std::min)(m_font->measure(brief ? second(t) : first(t)) + 2.0f * side, availableWidth()); };
        u32 rows = 1;
        if (more)
        {
            f32 at = 0.0f;
            for (const std::string& t : tabs) { const f32 w = widthOf(t); if (at > 0.0f && at + w > availableWidth()) { ++rows; at = 0.0f; } at += w + 1.0f; }
        }
        const Rect bar = allocate(availableWidth(), h * static_cast<f32>(rows));
        m_list->rectFilled(bar, m_style.headerBg);
        f32 x = bar.x, y = bar.y;
        for (usize i = 0; i < tabs.size(); ++i)
        {
            const std::string_view name = brief ? second(tabs[i]) : first(tabs[i]);
            const f32 w = widthOf(tabs[i]);
            if (more && x > bar.x && x + w > bar.right()) { x = bar.x; y += h; }
            const Rect r{ x, y, w, h };
            const u32 iid = id(first(tabs[i]));
            bool hovered, held;
            if (behavior(iid, r, hovered, held) && active != static_cast<i32>(i)) { active = static_cast<i32>(i); changed = true; }
            const bool on = active == static_cast<i32>(i);
            m_list->rectFilled(r, on ? m_style.panelBg : (hovered ? m_style.selectionHover : m_style.headerBg));
            if (on) m_list->rectFilled({ r.x, r.y, r.w, 2 }, m_style.accent);
            drawText(*m_list, { r.x + side, r.y + (h - m_font->lineHeight()) * 0.5f }, name, on ? m_style.text : m_style.textDim, r.right() - side + 1.0f);
            x += w + 1;
        }
        popId();
        return changed;
    }

    bool Context::splitter(std::string_view sid, const Rect& r, bool vertical, f32& value, f32 minV, f32 maxV)
    {
        const u32 spid = id(sid);
        bool hovered, held;
        behavior(spid, r, hovered, held);
        if (hovered || held) m_cursor = vertical ? platform::CursorShape::ResizeEW : platform::CursorShape::ResizeNS;
        bool changed = false;
        if (held)
        {
            const f32 delta = vertical ? (m_input->mouseX - m_activeStart.x) : (m_input->mouseY - m_activeStart.y);
            if (delta != 0.0f)
            {
                value = std::clamp(value + delta, minV, maxV);
                m_activeStart = { m_input->mouseX, m_input->mouseY };
                changed = true;
            }
        }
        m_list->rectFilled(r, (hovered || held) ? m_style.accentDim : m_style.border);
        return changed;
    }

    // =================================================================================
    // Menus & popups
    // =================================================================================
    bool Context::beginMenuBar(const Rect& r)
    {
        m_menuBarRect = r;
        m_list->rectFilled(r, m_style.headerBg);
        m_inMenuBar = true;
        m_menuBarCursor = { r.x + m_style.padding, r.y };
        return true;
    }

    void Context::endMenuBar()
    {
        m_inMenuBar = false;
        if (!m_input->mouseDown[0]) m_menuJustOpened = false;  // after all titles: the release over the one that opened keeps it open
    }

    bool Context::beginMenu(std::string_view label)
    {
        const std::string_view text = display(label);
        const f32 w = m_font->measure(text) + m_style.framePadding * 4;
        const Rect r{ m_menuBarCursor.x, m_menuBarRect.y, w, m_menuBarRect.h };
        m_menuBarCursor.x += w;
        const u32 mid = id(label);
        bool hovered, held;
        const bool clicked = behavior(mid, r, hovered, held);
        const bool hoverRaw = r.contains(m_input->mouseX, m_input->mouseY);
        if (clicked || (m_input->mousePressed[0] && hoverRaw && m_openMenu != mid))
        {
            if (m_openMenu == mid && clicked && !m_menuJustOpened) { m_openMenu = 0; m_popups.clear(); }
            else
            {
                m_openMenu = mid;
                m_popups.clear();
                m_popups.push_back({ mid, { r.x, r.bottom() }, {}, true, m_frame });
                m_menuJustOpened = true;
            }
        }
        else if (m_openMenu != 0 && m_openMenu != mid && hoverRaw)
        {
            m_openMenu = mid;  // slide between open menus
            m_popups.clear();
            m_popups.push_back({ mid, { r.x, r.bottom() }, {}, true, m_frame });
        }

        const bool open = (m_openMenu == mid);
        if (open || hovered) m_list->rectFilled(r, open ? m_style.selection : m_style.selectionHover);
        drawText(*m_list, { r.x + m_style.framePadding * 2, r.y + (r.h - m_font->lineHeight()) * 0.5f }, text, m_style.text);
        if (!open) return false;
        return beginPopup(std::to_string(mid), 260.0f * m_style.scale);
    }

    void Context::endMenu() { endPopup(); }

    bool Context::menuItem(std::string_view label, std::string_view shortcut, bool checked, bool enabled)
    {
        const std::string_view text = display(label);
        const f32 h = frameHeight();
        const Rect r = allocate(availableWidth(), h);
        const u32 iid = id(label);
        bool hovered = false, held = false;
        bool clicked = false;
        if (enabled) clicked = behavior(iid, r, hovered, held);
        if (hovered) m_list->rectFilled(r, m_style.selection);
        if (checked) icon(Icon::Check, Rect{ r.x, r.y, h, h }.shrink(h * 0.25f), m_style.checkMark);
        const u32 col = enabled ? m_style.text : m_style.textDim;
        drawText(*m_list, { r.x + h, r.y + (h - m_font->lineHeight()) * 0.5f }, text, col);
        if (!shortcut.empty()) drawText(*m_list, { r.right() - m_font->measure(shortcut) - m_style.framePadding * 2, r.y + (h - m_font->lineHeight()) * 0.5f }, shortcut, m_style.textDim);
        if (clicked)
        {
            m_popups.clear();
            m_openMenu = 0;
        }
        setLastItem(iid, r, hovered, clicked);
        return clicked;
    }

    bool Context::beginSubMenu(std::string_view label)
    {
        const f32 h = frameHeight();
        const Rect r = allocate(availableWidth(), h);
        const u32 sid = id(label);
        bool hovered = false, held = false;
        const bool clicked = behavior(sid, r, hovered, held);
        const auto at = [&](u32 key) { return std::ranges::find(m_popups, key, &PopupState::id); };
        const auto parent = at(m_currentPopup);
        if (parent == m_popups.end()) return false;  // closed by an entry above
        const f32 w = 270.0f * m_style.scale;
        bool open = at(sid) != m_popups.end();
        if ((hovered || clicked) && !open)
        {
            const Rect& list = panel().rect;
            m_popups.erase(parent + 1, m_popups.end());  // the list of its neighbour
            m_popups.push_back({ sid, { list.right() + w + 2 < m_width ? list.right() : (std::max)(list.x - w, 0.0f), r.y - m_style.framePadding }, {}, false, m_frame });
            open = true;
        }
        if (open || hovered) m_list->rectFilled(r, m_style.selection);
        drawText(*m_list, { r.x + h, r.y + (h - m_font->lineHeight()) * 0.5f }, display(label), m_style.text);
        icon(Icon::ArrowRight, Rect{ r.right() - h, r.y, h, h }.shrink(h * 0.32f), m_style.textDim);
        setLastItem(sid, r, hovered, clicked);
        return open && beginPopup(std::to_string(sid), w);
    }

    void Context::openPopup(std::string_view pid)
    {
        const u32 key = id(pid);
        for (const auto& p : m_popups) if (p.id == key) return;
        m_openPopupRequest = key;
    }

    bool Context::beginContextPopup(std::string_view pid)
    {
        if (m_last.rightClicked) openPopup(pid);
        return beginPopup(pid);
    }

    void Context::beginPopupList(const Rect& r, u32 key)
    {
        PanelState p{};
        p.id          = static_cast<u32>(r.x * 31 + r.y);
        p.rect        = r;
        p.inner       = r.shrink(m_style.framePadding);
        p.scrollable  = false;
        p.scroll      = storage(key ^ 0x5C011u, 0.0f);
        p.savedCursor = m_cursorPos;
        p.savedList   = m_list;
        p.savedPopup  = m_currentPopup;
        p.isPopup     = true;
        m_list = &m_overlay;
        m_list->pushClip({ 0, 0, m_width, m_height }, false);  // not that of the list it hangs on
        m_list->rectFilled({ r.x + 3, r.y + 3, r.w, r.h }, rgba(0, 0, 0, 90));
        m_list->rectFilled(r, m_style.popupBg);
        m_list->rect(r, m_style.border);
        m_list->popClip();
        m_list->pushClip(r, false);
        m_cursorPos   = { p.inner.x, p.inner.y - p.scroll };
        p.startCursor = m_cursorPos;
        p.prevLineY   = m_cursorPos.y;
        m_panels.push_back(p);
        m_sameLine = false;
    }

    void Context::endPopupList()
    {
        PanelState& p = panel();
        m_list->popClip();
        m_list = p.savedList;
        m_cursorPos = p.savedCursor;
        m_currentPopup = p.savedPopup;
        m_panels.pop_back();
    }

    bool Context::beginPopup(std::string_view pid, f32 width)
    {
        // Popups opened via combo()/beginMenu() use the numeric id as their name.
        u32 key = id(pid);
        PopupState* state = nullptr;
        for (auto& p : m_popups)
        {
            if (p.id == key) { state = &p; break; }
        }
        if (!state)
        {
            // Allow numeric-id popups (combo / menu) registered with their raw id.
            u32 raw = 0;
            const char* b = pid.data();
            if (std::from_chars(b, b + pid.size(), raw).ec == std::errc())
            {
                for (auto& p : m_popups) if (p.id == raw) { state = &p; key = raw; break; }
            }
        }
        if (!state) return false;

        const f32 w = width > 0 ? width : 220.0f * m_style.scale;
        const f32 top = m_menuBarRect.bottom();  // a list never covers the menu bar; one that is too long scrolls
        const f32 h = (std::min)(storage(key ^ 0x9090u, frameHeight() * 4), (std::max)(m_height - top - 4, frameHeight() * 2));
        f32 x = state->pos.x, y = state->pos.y;
        x = (std::min)(x, m_width - w - 2);
        y = (std::max)((std::min)(y, m_height - h - 2), top);
        state->rect = { x, y, w, h };
        const Rect rect = state->rect;
        beginPopupList(rect, key);
        m_currentPopup = key;
        pushId(static_cast<u64>(key));
        return true;
    }

    void Context::endPopup()
    {
        popId();
        PanelState& p = panel();
        const f32 contentH = m_cursorPos.y - p.startCursor.y + m_style.framePadding * 2 - m_style.itemSpacing;
        storage(m_currentPopup ^ 0x9090u, 0.0f) = contentH;
        f32& scroll = storage(m_currentPopup ^ 0x5C011u, 0.0f);
        const f32 most = (std::max)(contentH - p.rect.h, 0.0f);
        if (most > 0.0f)
        {
            if (isHovering(p.rect)) scroll -= m_input->wheel * frameHeight() * 3.0f;
            const f32 track = p.rect.h - 4, thumb = track * p.rect.h / contentH;
            m_list->rectFilled({ p.rect.right() - 5, p.rect.y + 2 + (track - thumb) * std::clamp(scroll / most, 0.0f, 1.0f), 3, thumb }, m_style.buttonHover);
        }
        scroll = std::clamp(scroll, 0.0f, most);
        const u32 closing = m_closePopupRequest ? m_currentPopup : 0;
        endPopupList();
        if (closing)
        {
            m_closePopupRequest = false;
            std::erase_if(m_popups, [closing](const PopupState& s) { return s.id == closing; });
            if (m_openMenu == closing) m_openMenu = 0;
        }
    }

    void Context::closeCurrentPopup() { m_closePopupRequest = true; }

    void Context::tooltip(std::string_view t)
    {
        if (m_last.hovered && !m_input->mouseDown[0] && !t.empty())
        {
            m_tooltip = std::string(t);
            m_tooltipPos = { m_input->mouseX, m_input->mouseY };
        }
    }
}

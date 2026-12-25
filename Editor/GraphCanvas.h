#pragma once
// =====================================================================================
// Shared Node Graph Canvas Utilities (reused by LogicGraphPanel and AnimGraphPanel).
// Provides pan/zoom transforms, grid background, cubic Bezier wires, directed state
// transition arrows, case-insensitive search ranking, undo/redo snapshots, and atomic
// file writes.
// =====================================================================================

#include <Acheron/Platform/AppWindow.h>
#include <Acheron/UI/Ui.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace acheron::editor
{
    inline constexpr usize kGraphMaxUndo = 200;

    inline u32 graphFaded(u32 color, f32 alpha) noexcept
    {
        return (color & 0x00FFFFFFu) | (static_cast<u32>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f) << 24);
    }

    inline bool graphContainsNoCase(std::string_view hay, std::string_view needle) noexcept
    {
        return needle.empty() || std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
            return std::tolower(static_cast<u8>(a)) == std::tolower(static_cast<u8>(b));
        }) != hay.end();
    }

    inline std::string graphShortened(std::string s, usize most)
    {
        if (s.size() > most && most > 2) { s.resize(most - 2); s += ".."; }
        return s;
    }

    inline bool graphWriteFileAtomic(const std::string& path, const std::string& text)
    {
        std::error_code ec;
        const std::filesystem::path p(path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        const std::string next = path + ".tmp";
        {
            std::ofstream f(next, std::ios::binary | std::ios::trunc);
            if (!f || !f.write(text.data(), static_cast<std::streamsize>(text.size()))) return false;
        }
        std::filesystem::rename(next, path, ec);
        return !ec;
    }

    struct GraphCanvasNav
    {
        Vec2 pan{};
        f32 zoom{ 1.0f };
        u32 fit{ 2 };
        bool large{ false };
        bool hasKeys{ false };

        [[nodiscard]] Vec2 toGraph(const ui::Rect& canvas, f32 uiScale, Vec2 screenPos) const noexcept
        {
            const f32 z = zoom * uiScale;
            return { (screenPos.x - canvas.x) / z - pan.x, (screenPos.y - canvas.y) / z - pan.y };
        }

        [[nodiscard]] Vec2 toScreen(const ui::Rect& canvas, f32 uiScale, Vec2 graphPos) const noexcept
        {
            const f32 z = zoom * uiScale;
            return { canvas.x + (graphPos.x + pan.x) * z, canvas.y + (graphPos.y + pan.y) * z };
        }

        void handleZoom(const ui::Rect& canvas, f32 uiScale, Vec2 mouse, f32 wheel, f32 minZoom = 0.05f, f32 maxZoom = 2.0f) noexcept
        {
            if (wheel == 0.0f) return;
            const Vec2 fixed = toGraph(canvas, uiScale, mouse);
            zoom = std::clamp(zoom * std::pow(1.15f, wheel), minZoom, maxZoom);
            pan  = { (mouse.x - canvas.x) / (zoom * uiScale) - fixed.x, (mouse.y - canvas.y) / (zoom * uiScale) - fixed.y };
        }

        void fitBounds(const ui::Rect& canvas, f32 uiScale, Vec2 lo, Vec2 hi, f32 pad = 28.0f, f32 maxZoom = 1.0f) noexcept
        {
            if (canvas.w < 40.0f || canvas.h < 40.0f || hi.x <= lo.x || hi.y <= lo.y) return;
            zoom = std::clamp((std::min)(canvas.w / uiScale / (hi.x - lo.x + pad * 2.0f),
                                         canvas.h / uiScale / (hi.y - lo.y + pad * 2.0f)), 0.05f, maxZoom);
            pan  = { canvas.w / uiScale / zoom * 0.5f - (lo.x + hi.x) * 0.5f,
                     canvas.h / uiScale / zoom * 0.5f - (lo.y + hi.y) * 0.5f };
        }

        void drawGrid(ui::DrawList& dl, const ui::Rect& canvas, f32 uiScale, f32 cellSize = 32.0f) const
        {
            dl.rectFilled(canvas, ui::rgba(20, 21, 25));
            if (zoom <= 0.25f) return;
            const f32 z = zoom * uiScale;
            const f32 grid = cellSize * z;
            if (grid < 4.0f) return;
            const f32 ox = std::fmod(pan.x * z, grid);
            const f32 oy = std::fmod(pan.y * z, grid);
            for (f32 x = canvas.x + ox; x < canvas.right(); x += grid)
                if (x >= canvas.x) dl.line({ x, canvas.y }, { x, canvas.bottom() }, ui::rgba(29, 31, 36));
            for (f32 y = canvas.y + oy; y < canvas.bottom(); y += grid)
                if (y >= canvas.y) dl.line({ canvas.x, y }, { canvas.right(), y }, ui::rgba(29, 31, 36));
        }
    };

    inline void drawGraphBezierWire(ui::DrawList& dl, Vec2 a, Vec2 b, u32 color, f32 width)
    {
        const f32 dx = (std::max)(30.0f, std::abs(b.x - a.x) * 0.5f);
        const Vec2 p1{ a.x + dx, a.y }, p2{ b.x - dx, b.y };
        const i32 steps = std::clamp(static_cast<i32>((b - a).length() / 14.0f), 8, 40);
        Vec2 last = a;
        for (i32 i = 1; i <= steps; ++i)
        {
            const f32 t = static_cast<f32>(i) / static_cast<f32>(steps), u = 1.0f - t;
            const Vec2 p = a * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + b * (t * t * t);
            dl.line(last, p, color, width);
            last = p;
        }
    }

    // Distance from point `p` to segment `a`-`b`, used for transition arrow hit-testing.
    inline f32 graphDistToSegment(Vec2 p, Vec2 a, Vec2 b) noexcept
    {
        const Vec2 ab = b - a;
        const f32 len2 = ab.lengthSq();
        if (len2 < 1e-6f) return (p - a).length();
        const f32 t = std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / len2, 0.0f, 1.0f);
        return (p - (a + ab * t)).length();
    }

    // Draws a directed state-transition line with midpoint chevron/arrowhead, optional side offset for bidirectional pairs.
    inline void drawGraphDirectedArrow(ui::DrawList& dl, Vec2 a, Vec2 b, u32 color, f32 width, f32 arrowSize, f32 sideOffset = 0.0f, f32 progress = -1.0f)
    {
        Vec2 dir = b - a;
        const f32 len = dir.length();
        if (len < 1e-3f) return;
        dir = dir * (1.0f / len);
        const Vec2 perp{ -dir.y, dir.x };
        const Vec2 aOff = a + perp * sideOffset;
        const Vec2 bOff = b + perp * sideOffset;
        dl.line(aOff, bOff, color, width);
        if (progress >= 0.0f && progress <= 1.0f)
        {
            const Vec2 progPt = aOff + (bOff - aOff) * progress;
            dl.line(aOff, progPt, ui::rgba(110, 240, 150), width + 1.8f);
            dl.circleFilled(progPt, arrowSize * 0.55f, ui::rgba(255, 245, 160), 12);
        }
        const Vec2 mid = (aOff + bOff) * 0.5f;
        const Vec2 tip = mid + dir * (arrowSize * 0.7f);
        const Vec2 base = mid - dir * (arrowSize * 0.5f);
        dl.triangle(tip, base + perp * (arrowSize * 0.55f), base - perp * (arrowSize * 0.55f), color);
    }

    struct GraphUndoStack
    {
        std::string text;
        std::string onDisk;
        std::deque<std::string> undo;
        std::deque<std::string> redo;

        [[nodiscard]] bool dirty() const noexcept { return text != onDisk; }

        void reset(std::string initial)
        {
            text   = std::move(initial);
            onDisk = text;
            undo.clear();
            redo.clear();
        }

        bool push(std::string next, bool newStep = true)
        {
            if (next == text) return false;
            if (newStep || undo.empty())
            {
                undo.push_back(std::move(text));
                if (undo.size() > kGraphMaxUndo) undo.pop_front();
            }
            redo.clear();
            text = std::move(next);
            return true;
        }

        bool step(bool back)
        {
            auto& from = back ? undo : redo;
            if (from.empty()) return false;
            (back ? redo : undo).push_back(std::move(text));
            text = std::move(from.back());
            from.pop_back();
            return true;
        }
    };
}

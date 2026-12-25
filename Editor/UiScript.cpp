#include "UiScript.h"
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <sstream>

namespace acheron::editor
{
    void UiScript::load(const std::string& text)
    {
        std::stringstream s(text);
        for (std::string step; std::getline(s, step, ';');)
        {
            step.erase(0, step.find_first_not_of(' '));
            if (!step.empty()) m_steps.push_back(step);
        }
        m_input.mouseX = m_input.mouseY = -1.0e4f;
        m_loaded = true;
    }

    const platform::InputState& UiScript::next(const ui::Context& ui)
    {
        platform::InputState& in = m_input;
        in.keyPressed.fill(false);
        in.keyReleased.fill(false);
        in.mousePressed.fill(false);
        in.mouseReleased.fill(false);
        in.mouseDoubleClicked.fill(false);
        in.rawDeltaX = in.rawDeltaY = in.wheel = 0.0f;
        in.chars.clear();
        in.pad.pressed = in.pad.released = 0;
        if (m_steps.empty()) return in;

        std::string step = m_steps.front();
        const usize space = step.find(' ');
        const std::string what = step.substr(0, space);
        const std::string rest = space == std::string::npos ? std::string() : step.substr(space + 1);
        const auto done = [&] { m_steps.pop_front(); m_frame = 0; };
        const auto button = [&](usize b, bool down) { if (in.mouseDown[b] == down) return; in.mouseDown[b] = down; (down ? in.mousePressed : in.mouseReleased)[b] = true; };
        const auto place = [&]() -> std::optional<Vec2> {
            char* end = nullptr;
            const f32 x = std::strtof(rest.c_str(), &end);
            if (end != rest.c_str() && *end == ' ')
            {
                const char* second = end + 1;
                const f32 y = std::strtof(second, &end);
                if (end != second && *end == 0) return Vec2{ x, y };
            }
            return ui.whereIs(rest); };
        const auto moveTo = [&](Vec2 p) { in.rawDeltaX = p.x - in.mouseX; in.rawDeltaY = p.y - in.mouseY; in.mouseX = p.x; in.mouseY = p.y; };
        const auto lost = [&] {
            if (++m_frame < 120) return;
            ACH_LOG_ERROR("UiScript", "'{}': there is nothing called '{}'", step, rest);
            m_failed = true;
            m_steps.clear(); };

        if (what == "wait") { if (++m_frame >= static_cast<u32>((std::max)(std::atoi(rest.c_str()), 1))) done(); }
        else if (what == "down" || what == "up") { button(0, what == "down"); done(); }
        else if (what == "hands")  // hands ctrl+shift: held until the next such step (T25.3)
        {
            in.ctrl  = rest.find("ctrl") != std::string::npos;
            in.shift = rest.find("shift") != std::string::npos;
            in.alt   = rest.find("alt") != std::string::npos;
            done();
        }
        else if (what == "wheel") { in.wheel = std::strtof(rest.c_str(), nullptr); done(); }
        else if (what == "type")
        {
            for (const char c : rest) in.chars.push_back(static_cast<u8>(c));
            done();
        }
        else if (what == "hold" && rest.size() > 1)
        {
            const u8 vk = static_cast<u8>(std::toupper(static_cast<u8>(rest[0])));
            in.keyPressed[vk] = m_frame == 0;
            in.keyDown[vk]    = m_frame < static_cast<u32>((std::max)(std::atoi(rest.c_str() + 1), 1));
            if (!in.keyDown[vk]) { in.keyReleased[vk] = true; done(); } else ++m_frame;
        }
        else if (what == "press")  // press PadX 3, press MouseLeft: a named button for some frames (T21.6)
        {
            const usize gap = rest.find(' ');
            const i32 code = platform::inputCode(rest.substr(0, gap));
            const u32 frames = gap == std::string::npos ? 3u : static_cast<u32>((std::max)(std::atoi(rest.c_str() + gap), 1));
            if (code == 0) { ACH_LOG_ERROR("UiScript", "there is no button '{}'", rest); m_failed = true; }
            const bool down = m_frame < frames;
            if (code >= 512) { in.pad.connected = true; in.pad.setDown(down ? in.pad.down | (1u << (code - 512)) : in.pad.down & ~(1u << (code - 512))); }
            else if (code >= 256) button(static_cast<usize>(code - 256), down);
            else { in.keyPressed[static_cast<usize>(code)] = m_frame == 0; in.keyDown[static_cast<usize>(code)] = down; if (!down) in.keyReleased[static_cast<usize>(code)] = true; }
            if (down) ++m_frame; else done();
        }
        else if (what == "stick")  // stick 0 1: the left one stays there until the next such step
        {
            in.pad.connected = true;
            char* next = nullptr;
            in.pad.leftX = std::strtof(rest.c_str(), &next);
            in.pad.leftY = std::strtof(next, nullptr);
            done();
        }
        else if (what == "key")
        {
            in.ctrl = in.shift = in.alt = false;
            usize at = 0;
            for (usize plus; (plus = rest.find('+', at)) != std::string::npos; at = plus + 1)
            {
                const std::string mod = rest.substr(at, plus - at);
                (mod == "ctrl" ? in.ctrl : (mod == "shift" ? in.shift : in.alt)) = m_frame == 0;
            }
            const std::string key = rest.substr(at);
            struct Named { const char* name; u8 vk; };
            static constexpr Named kNamed[] = { { "Delete", VK_DELETE }, { "Enter", VK_RETURN }, { "Escape", VK_ESCAPE }, { "Tab", VK_TAB }, { "Back", VK_BACK },
                { "Left", VK_LEFT }, { "Right", VK_RIGHT }, { "Up", VK_UP }, { "Down", VK_DOWN }, { "Space", VK_SPACE }, { "F9", VK_F9 }, { "F10", VK_F10 }, { "F5", VK_F5 }, { "End", VK_END } };
            u8 vk = key.size() == 1 ? static_cast<u8>(std::toupper(static_cast<u8>(key[0]))) : 0;
            for (const Named& n : kNamed) if (key == n.name) vk = n.vk;
            if (vk == 0) { ACH_LOG_ERROR("UiScript", "there is no key '{}'", key); m_failed = true; }
            const bool down = m_frame == 0;
            in.keyDown[vk] = down;
            (down ? in.keyPressed : in.keyReleased)[vk] = true;
            if (++m_frame == 2) done();
        }
        else if (what == "move" || what == "click" || what == "right" || what == "double")
        {
            const usize b = what == "right" ? 1 : 0;
            if (m_frame >= 1000)  // the mouse is there: one frame to notice it, then down, then up
            {
                const u32 at = m_frame++ - 1000;
                if (at == 1) { button(b, true); in.mouseDoubleClicked[0] = what == "double"; }
                if (at == 2) { button(b, false); done(); }
                return in;
            }
            const auto p = place();
            if (!p) { lost(); return in; }
            moveTo(*p);
            if (what == "move") done(); else m_frame = 1001;
        }
        else if (what == "drag")
        {
            constexpr u32 kSteps = 8;
            std::optional<Vec2> p;
            if (rest.starts_with("by "))  // T22.3: drag by 0 60 = from where the mouse is
            {
                char* next = nullptr;
                const f32 x = std::strtof(rest.c_str() + 3, &next), y = std::strtof(next, nullptr);
                p = (m_frame ? m_from : Vec2{ in.mouseX, in.mouseY }) + Vec2{ x, y };
            }
            else p = place();
            if (!p) { lost(); return in; }
            if (m_frame >= 120) m_frame = 0;
            if (m_frame == 0) { m_from = { in.mouseX, in.mouseY }; button(0, true); }
            else if (m_frame <= kSteps) moveTo(m_from + (*p - m_from) * (static_cast<f32>(m_frame) / kSteps));
            else if (m_frame == kSteps + 2) { button(0, false); done(); return in; }
            ++m_frame;
        }
        else
        {
            ACH_LOG_ERROR("UiScript", "there is no step '{}'", what);
            m_failed = true;
            m_steps.clear();
        }
        if (m_steps.empty()) ACH_LOG_INFO("UiScript", "{}", m_failed ? "ended early" : "all steps done");
        return in;
    }
}

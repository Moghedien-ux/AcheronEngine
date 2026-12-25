#pragma once
// Plays mouse and keyboard from a line of text (--ui "..."), so tools can be tried without a hand on the mouse (T21.4).
//   click New Graph        a widget by its label (what is before ##), or "click 640 360"; also: right, double
//   move 640 360 / move name    drag name|x y (from where the mouse is, with the left button)    down / up
//   type some text         key ctrl+Z, key Delete, key Enter        hold W 60 (frames)        wheel -2        wait 30 (frames)
//   press PadX 3 (frames)  press MouseLeft        stick 0 1 (left one, until the next such step)
// Steps are separated by ';'. A label that does not turn up within two seconds is an error and ends the script.
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/UI/Ui.h>
#include <deque>
#include <string>

namespace acheron::editor
{
    class UiScript
    {
    public:
        void load(const std::string& text);
        [[nodiscard]] bool active() const noexcept { return m_loaded; }
        [[nodiscard]] bool failed() const noexcept { return m_failed; }
        // The input of this frame, instead of that of the window.
        const platform::InputState& next(const ui::Context& ui);

    private:
        std::deque<std::string> m_steps;
        platform::InputState m_input{};
        Vec2 m_from{};
        u32 m_frame{ 0 };  // of the current step
        bool m_loaded{ false }, m_failed{ false };
    };
}

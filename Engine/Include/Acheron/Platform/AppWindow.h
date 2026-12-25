#pragma once

#include <Acheron/Core/Types.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron::platform
{
    enum class MouseButton : u8 { Left = 0, Right = 1, Middle = 2, Count = 3 };
    enum class CursorShape : u8 { Arrow, TextBeam, ResizeEW, ResizeNS, ResizeAll, Hand, Hidden };

    // T21.6: the first game controller (XInput). Triggers count as buttons beyond a third of their way.
    struct Gamepad
    {
        enum Button : u32
        {
            Up = 0x1, Down = 0x2, Left = 0x4, Right = 0x8, Start = 0x10, Back = 0x20, LS = 0x40, RS = 0x80,
            LB = 0x100, RB = 0x200, LT = 0x400, RT = 0x800, A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000
        };
        bool connected{ false };
        u32 number{ 0 };                                                    // T26.13: 0 .. 3, for AppWindow::vibrate
        u32 down{ 0 }, pressed{ 0 }, released{ 0 };
        f32 leftX{ 0.0f }, leftY{ 0.0f }, rightX{ 0.0f }, rightY{ 0.0f };  // -1 .. 1, without the dead middle; + = right, up
        f32 leftTrigger{ 0.0f }, rightTrigger{ 0.0f };                     // 0 .. 1
        void setDown(u32 now) noexcept { pressed = now & ~down; released = down & ~now; down = now; }
    };

    class InputMap;
    struct PlayerInputs;
    inline constexpr i32 kMostPlayers = 16;  // T25.8: of a game on several computers; four of them at one screen

    struct GivenActions;

    // Per-frame input snapshot. "Pressed/Released" are edges since the previous update().
    struct InputState
    {
        std::array<bool, 256> keyDown{};
        std::array<bool, 256> keyPressed{};   // includes OS auto-repeat (good for text fields)
        std::array<bool, 256> keyReleased{};
        std::array<bool, 3> mouseDown{};
        std::array<bool, 3> mousePressed{};
        std::array<bool, 3> mouseReleased{};
        std::array<bool, 3> mouseDoubleClicked{};
        f32 mouseX{ 0.0f }, mouseY{ 0.0f };          // client-area pixels
        f32 rawDeltaX{ 0.0f }, rawDeltaY{ 0.0f };    // high-precision relative motion (raw input)
        f32 wheel{ 0.0f };                           // notches this frame
        std::vector<u32> chars;                      // UTF-32 text typed this frame
        bool ctrl{ false }, shift{ false }, alt{ false };
        Gamepad pad;                                  // the first one
        std::array<Gamepad, 3> morePads{};            // T25.7: the others
        const PlayerInputs* players{ nullptr };       // T25.7: this is the input of all; set while several share it
        [[nodiscard]] const InputState* of(i32 player) const noexcept;       // what one of them does; may be null
        [[nodiscard]] Vec3 forwardOf(i32 player, const Vec3& otherwise) const noexcept;  // where the camera of that one looks
        bool usingPad{ false };                       // T21.7: what the player touched last, for the keys on the screen
        void noteDevice() noexcept;
        const GivenActions* given{ nullptr };         // T25.8: the actions are these, whatever the keys say
        const InputMap* map{ nullptr };               // T21.7: what the actions are; null = InputMap::standard()
        [[nodiscard]] const InputMap& actions() const noexcept;

        [[nodiscard]] bool down(int vk) const noexcept { return keyDown[static_cast<u8>(vk)]; }
        [[nodiscard]] bool pressed(int vk) const noexcept { return keyPressed[static_cast<u8>(vk)]; }
        [[nodiscard]] bool mouse(MouseButton b) const noexcept { return mouseDown[static_cast<u8>(b)]; }
        [[nodiscard]] bool clicked(MouseButton b) const noexcept { return mousePressed[static_cast<u8>(b)]; }
        // T21.6: a key, mouse button or pad button by name: "E", "Space", "MouseLeft", "PadX", or an action (T21.7): "Jump"; several with | between them.
        [[nodiscard]] bool named(std::string_view names, bool justPressed) const noexcept;
    };
    struct PlayerInputs  // Game/Players.h fills it
    {
        std::array<const InputState*, kMostPlayers> of{};
        std::array<Vec3, kMostPlayers> forward;
        PlayerInputs() { forward.fill({ 0, 0, 1 }); }
    };
    inline const InputState* InputState::of(i32 player) const noexcept { return players && player >= 0 && player < kMostPlayers ? players->of[static_cast<usize>(player)] : this; }
    inline Vec3 InputState::forwardOf(i32 player, const Vec3& otherwise) const noexcept { return players && player >= 0 && player < kMostPlayers ? players->forward[static_cast<usize>(player)] : otherwise; }
    [[nodiscard]] i32 inputCode(std::string_view name) noexcept;  // key code; 256 + mouse button; 512 + number of the pad's bit; 0 = no such name
    [[nodiscard]] std::span<const std::string_view> inputNames() noexcept;         // all of them

    struct AppWindowDesc
    {
        std::wstring title{ L"Acheron" };
        u32 width{ 1600 };
        u32 height{ 900 };
        bool maximized{ false };
    };

    // ---------------------------------------------------------------------------------
    // AppWindow — Win32 window + input for engine tools and games (per-monitor DPI aware,
    // raw mouse input, text input, cursor shapes, clipboard, native file dialogs).
    // ---------------------------------------------------------------------------------
    class AppWindow : NonCopyable
    {
    public:
        explicit AppWindow(const AppWindowDesc& desc);
        ~AppWindow();

        // Clears per-frame edges, then processes all pending messages. False once closed.
        bool update();

        [[nodiscard]] HWND handle() const noexcept { return m_hwnd; }
        [[nodiscard]] u32 width() const noexcept { return m_width; }
        [[nodiscard]] u32 height() const noexcept { return m_height; }
        [[nodiscard]] bool minimized() const noexcept { return m_minimized; }
        [[nodiscard]] bool focused() const noexcept { return m_focused; }
        [[nodiscard]] f32 dpiScale() const noexcept { return m_dpiScale; }
        [[nodiscard]] bool consumeResize() noexcept { const bool r = m_resized; m_resized = false; return r; }
        [[nodiscard]] const InputState& input() const noexcept { return m_input; }

        void setTitle(const std::wstring& title);
        void setCursor(CursorShape shape) noexcept { m_cursor = shape; }
        // Hides the cursor and keeps it in place (FPS-style camera); raw deltas keep flowing.
        void setMouseLocked(bool locked);
        // Replaces all input with a neutral snapshot from the next update() on (deterministic offline capture).
        void setInputFrozen(bool frozen) noexcept { m_inputFrozen = frozen; }
        void setInputMap(const InputMap* map) noexcept { m_inputMap = map; m_input.map = map; }
        void replaceInput(const InputState& input) { const bool pad = m_input.usingPad; m_input = input; m_input.map = m_inputMap; m_input.usingPad = pad; m_input.noteDevice(); }  // of this frame: scripted input of tests
        void resize(u32 width, u32 height);
        void setFullscreen(bool on);  // T25.10: all of the monitor it is on, without a frame; the desktop keeps its resolution
        [[nodiscard]] bool fullscreen() const noexcept { return m_fullscreen; }
        void vibrate(u32 pad, f32 low, f32 high);  // T26.13: 0 .. 1 for the heavy and the light motor, until something else is said; still while the window is not in front
        void requestClose();
        void stayOpen() noexcept { m_closed = false; }  // after update() has said that the window was closed

        static void setClipboardText(const std::string& utf8);
        [[nodiscard]] static std::string clipboardText();
        // filter example: "Scenes (*.achscene)\0*.achscene\0All files\0*.*\0"
        [[nodiscard]] std::optional<std::string> openFileDialog(const wchar_t* filter) const;
        [[nodiscard]] std::optional<std::string> folderDialog() const;  // T25.10
        [[nodiscard]] std::optional<std::string> saveFileDialog(const wchar_t* filter, const wchar_t* defaultExt) const;

    private:
        static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
        LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);
        void applyCursor();
        void pollGamepad();
        void sendVibration();

        HWND m_hwnd{ nullptr };
        u32 m_width{ 0 }, m_height{ 0 };
        f32 m_dpiScale{ 1.0f };
        bool m_minimized{ false };
        bool m_focused{ true };
        bool m_resized{ false };
        bool m_closed{ false };
        bool m_fullscreen{ false };
        WINDOWPLACEMENT m_before{ sizeof(WINDOWPLACEMENT) };  // where it was
        bool m_mouseLocked{ false };
        bool m_inputFrozen{ false };
        POINT m_lockPoint{};
        CursorShape m_cursor{ CursorShape::Arrow };
        InputState m_input{};
        const InputMap* m_inputMap{ nullptr };
        std::array<u64, 4> m_padCheck{};  // when to look for a controller again (GetTickCount64)
        std::array<std::array<u16, 2>, 4> m_motors{}, m_motorsSent{};
        u32 m_highSurrogate{ 0 };
    };

    std::string toUtf8(const std::wstring& w);
    std::wstring toWide(const std::string& s);
}

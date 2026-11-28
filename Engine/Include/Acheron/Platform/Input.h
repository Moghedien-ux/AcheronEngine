#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Windows.h>
#include <array>

namespace acheron
{
    enum class MouseButton : u8
    {
        Left   = 0,
        Right  = 1,
        Middle = 2
    };

    class Input final : NonCopyable
    {
    public:
        explicit Input(HWND hwnd);

        void update(bool windowFocused);
        void onMouseWheel(f32 delta) noexcept { m_wheelAccum += delta; }

        [[nodiscard]] bool isKeyDown(i32 vk) const noexcept;
        [[nodiscard]] bool isKeyPressed(i32 vk) const noexcept;
        [[nodiscard]] bool isKeyReleased(i32 vk) const noexcept;

        [[nodiscard]] bool isMouseDown(MouseButton btn) const noexcept;
        [[nodiscard]] bool isMousePressed(MouseButton btn) const noexcept;
        [[nodiscard]] bool isMouseReleased(MouseButton btn) const noexcept;

        // Client-space coordinates (0..width, 0..height)
        [[nodiscard]] Vec2 mousePosition() const noexcept { return m_mouseClient; }
        [[nodiscard]] Vec2 mouseDelta() const noexcept { return m_mouseDelta; }
        [[nodiscard]] f32 scrollDelta() const noexcept { return m_wheelDelta; }

        void setCursorLocked(bool locked);
        [[nodiscard]] bool isCursorLocked() const noexcept { return m_cursorLocked; }

    private:
        HWND m_hwnd{ nullptr };
        std::array<u8, 256> m_keys{};
        std::array<u8, 256> m_prevKeys{};
        std::array<bool, 3> m_mouse{};
        std::array<bool, 3> m_prevMouse{};

        Vec2 m_mouseClient{};
        Vec2 m_prevMouseScreen{};
        Vec2 m_mouseDelta{};
        f32 m_wheelAccum{ 0.0f };
        f32 m_wheelDelta{ 0.0f };
        bool m_firstUpdate{ true };
        bool m_cursorLocked{ false };
    };
}

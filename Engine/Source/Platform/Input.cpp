#include <Acheron/Platform/Input.h>
#include <cstring>

namespace acheron
{
    Input::Input(HWND hwnd) : m_hwnd(hwnd) {}

    void Input::update(bool windowFocused)
    {
        m_prevKeys = m_keys;
        m_prevMouse = m_mouse;
        m_wheelDelta = m_wheelAccum;
        m_wheelAccum = 0.0f;

        if (!windowFocused)
        {
            m_keys.fill(0);
            m_mouse.fill(false);
            m_mouseDelta = { 0.0f, 0.0f };
            m_firstUpdate = true;
            return;
        }

        if (!GetKeyboardState(m_keys.data()))
        {
            m_keys.fill(0);
        }

        m_mouse[0] = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        m_mouse[1] = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        m_mouse[2] = (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;

        POINT screenPt{};
        GetCursorPos(&screenPt);
        const Vec2 curScreen{ static_cast<f32>(screenPt.x), static_cast<f32>(screenPt.y) };

        POINT clientPt = screenPt;
        if (m_hwnd)
        {
            ScreenToClient(m_hwnd, &clientPt);
        }
        m_mouseClient = { static_cast<f32>(clientPt.x), static_cast<f32>(clientPt.y) };

        if (m_firstUpdate)
        {
            m_prevMouseScreen = curScreen;
            m_mouseDelta = { 0.0f, 0.0f };
            m_firstUpdate = false;
        }
        else
        {
            m_mouseDelta = curScreen - m_prevMouseScreen;
            m_prevMouseScreen = curScreen;
        }

        if (m_cursorLocked && m_hwnd)
        {
            RECT cr{};
            GetClientRect(m_hwnd, &cr);
            POINT center{ (cr.right - cr.left) / 2, (cr.bottom - cr.top) / 2 };
            ClientToScreen(m_hwnd, &center);
            SetCursorPos(center.x, center.y);
            m_prevMouseScreen = { static_cast<f32>(center.x), static_cast<f32>(center.y) };
        }
    }

    bool Input::isKeyDown(i32 vk) const noexcept
    {
        if (vk < 0 || vk >= 256) return false;
        return (m_keys[static_cast<usize>(vk)] & 0x80) != 0;
    }

    bool Input::isKeyPressed(i32 vk) const noexcept
    {
        if (vk < 0 || vk >= 256) return false;
        return ((m_keys[static_cast<usize>(vk)] & 0x80) != 0) &&
               ((m_prevKeys[static_cast<usize>(vk)] & 0x80) == 0);
    }

    bool Input::isKeyReleased(i32 vk) const noexcept
    {
        if (vk < 0 || vk >= 256) return false;
        return ((m_keys[static_cast<usize>(vk)] & 0x80) == 0) &&
               ((m_prevKeys[static_cast<usize>(vk)] & 0x80) != 0);
    }

    bool Input::isMouseDown(MouseButton btn) const noexcept
    {
        return m_mouse[static_cast<usize>(btn)];
    }

    bool Input::isMousePressed(MouseButton btn) const noexcept
    {
        const usize i = static_cast<usize>(btn);
        return m_mouse[i] && !m_prevMouse[i];
    }

    bool Input::isMouseReleased(MouseButton btn) const noexcept
    {
        const usize i = static_cast<usize>(btn);
        return !m_mouse[i] && m_prevMouse[i];
    }

    void Input::setCursorLocked(bool locked)
    {
        if (m_cursorLocked == locked) return;
        m_cursorLocked = locked;
        ShowCursor(locked ? FALSE : TRUE);
        m_firstUpdate = true;
    }
}

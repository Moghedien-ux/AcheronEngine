#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Core/EventBus.h>
#include <Windows.h>
#include <functional>
#include <string>

namespace acheron
{
    struct WindowDesc
    {
        std::wstring title{ L"Acheron Engine — DirectX 12" };
        u32 width{ 1600 };
        u32 height{ 920 };
        bool startMaximized{ false };
        HICON hIcon{ nullptr };
    };

    class Window final : NonCopyable
    {
    public:
        using MessageHook = std::function<bool(HWND, UINT, WPARAM, LPARAM)>;

        Window(const WindowDesc& desc, EventBus& eventBus);
        ~Window();

        // Returns false when WM_QUIT received
        bool pollEvents();

        void setTitle(const std::wstring& title);
        void toggleFullscreen();

        void setMessageHook(MessageHook hook) { m_messageHook = std::move(hook); }
        void setWheelCallback(std::function<void(f32)> cb) { m_wheelCallback = std::move(cb); }

        [[nodiscard]] HWND handle() const noexcept { return m_hwnd; }
        [[nodiscard]] Extent2u extent() const noexcept { return m_extent; }
        [[nodiscard]] bool isMinimized() const noexcept { return m_minimized; }
        [[nodiscard]] bool isFullscreen() const noexcept { return m_fullscreen; }
        [[nodiscard]] bool isFocused() const noexcept { return m_focused; }

    private:
        static LRESULT CALLBACK staticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
        LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

        EventBus& m_eventBus;
        HWND m_hwnd{ nullptr };
        Extent2u m_extent{};
        bool m_minimized{ false };
        bool m_fullscreen{ false };
        bool m_focused{ true };
        RECT m_windowedRect{};
        DWORD m_windowedStyle{ WS_OVERLAPPEDWINDOW };

        MessageHook m_messageHook;
        std::function<void(f32)> m_wheelCallback;
    };
}

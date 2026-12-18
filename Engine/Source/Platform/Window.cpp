#include <Acheron/Platform/Window.h>
#include <Acheron/Core/Logger.h>
#include <shellapi.h>

namespace acheron
{
    namespace
    {
        constexpr const wchar_t* kWindowClassName = L"AcheronEngineWindowClass";

        std::string wideToUtf8(const std::wstring& w)
        {
            if (w.empty()) return {};
            const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<usize>(len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
            return out;
        }
    }

    Window::Window(const WindowDesc& desc, EventBus& eventBus)
        : m_eventBus(eventBus)
        , m_extent{ desc.width, desc.height }
    {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        HINSTANCE hInstance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(WNDCLASSEXW);
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = staticWndProc;
        wc.hInstance     = hInstance;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.hIcon         = desc.hIcon;
        wc.hIconSm       = desc.hIcon;
        wc.lpszClassName = kWindowClassName;

        RegisterClassExW(&wc);

        RECT wr{ 0, 0, static_cast<LONG>(desc.width), static_cast<LONG>(desc.height) };
        AdjustWindowRectEx(&wr, m_windowedStyle, FALSE, 0);

        const int winW = wr.right - wr.left;
        const int winH = wr.bottom - wr.top;
        const int screenW = GetSystemMetrics(SM_CXSCREEN);
        const int screenH = GetSystemMetrics(SM_CYSCREEN);
        const int posX = (std::max)(0, (screenW - winW) / 2);
        const int posY = (std::max)(0, (screenH - winH) / 2);

        m_hwnd = CreateWindowExW(
            WS_EX_ACCEPTFILES,
            kWindowClassName,
            desc.title.c_str(),
            m_windowedStyle,
            posX, posY,
            winW, winH,
            nullptr, nullptr, hInstance, this);

        if (!m_hwnd)
        {
            throw EngineException("Failed to create Win32 window.");
        }

        // Apply window icon (small + big)
        if (desc.hIcon)
        {
            SendMessageW(m_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(desc.hIcon));
            SendMessageW(m_hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(desc.hIcon));
        }

        DragAcceptFiles(m_hwnd, TRUE);
        ShowWindow(m_hwnd, desc.startMaximized ? SW_SHOWMAXIMIZED : SW_SHOW);
        UpdateWindow(m_hwnd);

        RECT cr{};
        GetClientRect(m_hwnd, &cr);
        m_extent = { static_cast<u32>((std::max)(1L, cr.right - cr.left)),
                     static_cast<u32>((std::max)(1L, cr.bottom - cr.top)) };

        ACH_LOG_INFO("Platform", "Window created ({}x{}).", m_extent.width, m_extent.height);
    }

    Window::~Window()
    {
        if (m_hwnd)
        {
            SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, 0);
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
    }

    bool Window::pollEvents()
    {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                return false;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return true;
    }

    void Window::setTitle(const std::wstring& title)
    {
        if (m_hwnd) SetWindowTextW(m_hwnd, title.c_str());
    }

    void Window::toggleFullscreen()
    {
        if (!m_hwnd) return;
        m_fullscreen = !m_fullscreen;

        if (m_fullscreen)
        {
            GetWindowRect(m_hwnd, &m_windowedRect);
            SetWindowLongW(m_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);

            HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof(MONITORINFO) };
            GetMonitorInfoW(monitor, &mi);

            SetWindowPos(m_hwnd, HWND_TOP,
                mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_FRAMECHANGED | SWP_NOACTIVATE);
            ShowWindow(m_hwnd, SW_MAXIMIZE);
        }
        else
        {
            SetWindowLongW(m_hwnd, GWL_STYLE, m_windowedStyle | WS_VISIBLE);
            SetWindowPos(m_hwnd, HWND_NOTOPMOST,
                m_windowedRect.left, m_windowedRect.top,
                m_windowedRect.right - m_windowedRect.left,
                m_windowedRect.bottom - m_windowedRect.top,
                SWP_FRAMECHANGED | SWP_NOACTIVATE);
            ShowWindow(m_hwnd, SW_NORMAL);
        }
    }

    LRESULT CALLBACK Window::staticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        Window* self = nullptr;
        if (msg == WM_NCCREATE)
        {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<Window*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        else
        {
            self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }

        if (self)
        {
            return self->handleMessage(hwnd, msg, wp, lp);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT Window::handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (m_messageHook && m_messageHook(hwnd, msg, wp, lp))
        {
            return 1;
        }

        switch (msg)
        {
            case WM_SIZE:
            {
                const u32 w = LOWORD(lp);
                const u32 h = HIWORD(lp);
                m_minimized = (wp == SIZE_MINIMIZED) || (w == 0) || (h == 0);
                if (!m_minimized && (w != m_extent.width || h != m_extent.height))
                {
                    m_extent = { w, h };
                    m_eventBus.publish(WindowResizedEvent{ w, h });
                }
                return 0;
            }
            case WM_MOUSEWHEEL:
            {
                if (m_wheelCallback)
                {
                    const f32 delta = static_cast<f32>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<f32>(WHEEL_DELTA);
                    m_wheelCallback(delta);
                }
                return 0;
            }
            case WM_SYSKEYDOWN:
            {
                if (wp == VK_RETURN && (lp & (1 << 29)))
                {
                    toggleFullscreen();
                    return 0;
                }
                break;
            }
            case WM_DROPFILES:
            {
                HDROP hDrop = reinterpret_cast<HDROP>(wp);
                const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < count; ++i)
                {
                    const UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                    std::wstring path(len, L'\0');
                    DragQueryFileW(hDrop, i, path.data(), len + 1);
                    m_eventBus.publish(FileDroppedEvent{ wideToUtf8(path) });
                }
                DragFinish(hDrop);
                return 0;
            }
            case WM_SETFOCUS:
                m_focused = true;
                return 0;
            case WM_KILLFOCUS:
                m_focused = false;
                return 0;
            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

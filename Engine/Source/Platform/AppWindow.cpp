#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/Core/Logger.h>
#include <commdlg.h>
#include <windowsx.h>
#include <Xinput.h>  // types only: the library is loaded when it is there
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ShObjIdl.h>
#include <wrl/client.h>

namespace acheron::platform
{
    std::string toUtf8(const std::wstring& w)
    {
        if (w.empty()) return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<usize>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }

    std::wstring toWide(const std::string& s)
    {
        if (s.empty()) return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(static_cast<usize>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    AppWindow::AppWindow(const AppWindowDesc& desc)
    {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        // T16.8: Windows 11 may run a program whose window is not in front on slow cores at a low clock: every frame then took 2.5 times as long.
        PROCESS_POWER_THROTTLING_STATE full{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0 };
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &full, sizeof(full));

        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = &AppWindow::wndProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon         = LoadIconW(nullptr, IDI_APPLICATION);
        wc.lpszClassName = L"AcheronAppWindow";
        RegisterClassExW(&wc);

        const UINT dpi = GetDpiForSystem();
        m_dpiScale = static_cast<f32>(dpi) / 96.0f;
        RECT r{ 0, 0, static_cast<LONG>(desc.width), static_cast<LONG>(desc.height) };
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);

        m_hwnd = CreateWindowExW(0, wc.lpszClassName, desc.title.c_str(), WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, this);
        if (!m_hwnd) throw EngineException("CreateWindowExW failed");

        m_dpiScale = static_cast<f32>(GetDpiForWindow(m_hwnd)) / 96.0f;
        RECT cr{};
        GetClientRect(m_hwnd, &cr);
        m_width  = (std::max)(1L, cr.right - cr.left);
        m_height = (std::max)(1L, cr.bottom - cr.top);

        // Raw mouse input for precise, unaccelerated camera control.
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01;
        rid.usUsage     = 0x02;
        rid.hwndTarget  = m_hwnd;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));

        ShowWindow(m_hwnd, desc.maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
        UpdateWindow(m_hwnd);
    }

    AppWindow::~AppWindow()
    {
        for (u32 n = 0; n < 4; ++n) vibrate(n, 0.0f, 0.0f);
        sendVibration();
        if (m_hwnd) DestroyWindow(m_hwnd);
    }

    bool AppWindow::update()
    {
        m_input.keyPressed.fill(false);
        m_input.keyReleased.fill(false);
        m_input.mousePressed.fill(false);
        m_input.mouseReleased.fill(false);
        m_input.mouseDoubleClicked.fill(false);
        m_input.rawDeltaX = m_input.rawDeltaY = 0.0f;
        m_input.wheel = 0.0f;
        m_input.chars.clear();

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT) m_closed = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        m_input.ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        m_input.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        m_input.alt   = (GetKeyState(VK_MENU) & 0x8000) != 0;

        pollGamepad();
        if (m_mouseLocked && m_focused)
        {
            POINT p = m_lockPoint;
            ClientToScreen(m_hwnd, &p);
            SetCursorPos(p.x, p.y);
        }
        if (m_inputFrozen)
        {
            // Offline capture (--deterministic --frames): the OS mouse and keys must not reach the frame.
            m_input = InputState{};
            m_input.map    = m_inputMap;
            m_input.mouseX = m_input.mouseY = -1.0e4f;  // off every widget, so nothing hovers
        }
        m_input.noteDevice();
        applyCursor();
        return !m_closed;
    }

    void AppWindow::vibrate(u32 pad, f32 low, f32 high)
    {
        if (pad >= 4) return;
        const auto speed = [](f32 x) { return static_cast<u16>(std::lround(std::clamp(x, 0.0f, 1.0f) * 65535.0f)); };
        m_motors[pad] = { speed(low), speed(high) };
    }

    void AppWindow::sendVibration()
    {
        using SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
        static const SetState setState = [] {
            const HMODULE dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return dll ? reinterpret_cast<SetState>(reinterpret_cast<void*>(GetProcAddress(dll, "XInputSetState"))) : nullptr;
        }();
        for (u32 n = 0; n < 4; ++n)
        {
            const std::array<u16, 2> wanted = m_focused && !m_inputFrozen ? m_motors[n] : std::array<u16, 2>{};
            if (!(n == 0 ? m_input.pad : m_input.morePads[n - 1]).connected && wanted != std::array<u16, 2>{}) continue;
            if (!setState || wanted == m_motorsSent[n]) continue;
            XINPUT_VIBRATION v{ wanted[0], wanted[1] };
            (void)setState(n, &v);
            m_motorsSent[n] = wanted;
        }
    }

    void AppWindow::pollGamepad()
    {
        sendVibration();
        // Loaded by hand: a computer without it still runs the game.
        using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        static const GetState getState = [] {
            const HMODULE dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return dll ? reinterpret_cast<GetState>(reinterpret_cast<void*>(GetProcAddress(dll, "XInputGetState"))) : nullptr;
        }();
        const u64 now = GetTickCount64();
        for (u32 n = 0; n < 4; ++n)
        {
        Gamepad& pad = n == 0 ? m_input.pad : m_input.morePads[n - 1];
        XINPUT_STATE s{};
        // Asking for a controller that is not there takes long, so only every two seconds.
        if (!getState || !m_focused || (!pad.connected && now < m_padCheck[n]) || getState(n, &s) != ERROR_SUCCESS)
        {
            if (getState && m_focused && now >= m_padCheck[n]) m_padCheck[n] = now + 2000 + n * 130;
            if (m_focused) m_motorsSent[n] = {};  // one that comes back lies still
            Gamepad gone;
            gone.released = pad.down;
            pad = gone;
            continue;
        }
        pad.connected = true;
        pad.number = n;
        // Round dead zones; what is left of the way is stretched to 0 .. 1.
        const auto stick = [](SHORT x, SHORT y, f32 dead, f32& outX, f32& outY) {
            const f32 fx = static_cast<f32>(x) / 32767.0f, fy = static_cast<f32>(y) / 32767.0f, length = std::sqrt(fx * fx + fy * fy);
            const f32 k = length > dead ? (std::min)((length - dead) / (1.0f - dead), 1.0f) / length : 0.0f;
            outX = fx * k;
            outY = fy * k;
        };
        stick(s.Gamepad.sThumbLX, s.Gamepad.sThumbLY, 0.24f, pad.leftX, pad.leftY);
        stick(s.Gamepad.sThumbRX, s.Gamepad.sThumbRY, 0.26f, pad.rightX, pad.rightY);
        pad.leftTrigger  = static_cast<f32>(s.Gamepad.bLeftTrigger) / 255.0f;
        pad.rightTrigger = static_cast<f32>(s.Gamepad.bRightTrigger) / 255.0f;
        pad.setDown((s.Gamepad.wButtons & 0xF3FFu) | (pad.leftTrigger > 0.33f ? Gamepad::LT : 0u) | (pad.rightTrigger > 0.33f ? Gamepad::RT : 0u));
        }
    }

    namespace
    {
        struct Named { std::string_view name; i32 code; };
        constexpr Named kNames[] = {
            { "Space", VK_SPACE }, { "Shift", VK_SHIFT }, { "Ctrl", VK_CONTROL }, { "Alt", VK_MENU }, { "Enter", VK_RETURN }, { "Tab", VK_TAB }, { "Escape", VK_ESCAPE },
            { "Up", VK_UP }, { "Down", VK_DOWN }, { "Left", VK_LEFT }, { "Right", VK_RIGHT }, { "MouseLeft", 256 }, { "MouseRight", 257 }, { "MouseMiddle", 258 },
            { "PadUp", 512 }, { "PadDown", 513 }, { "PadLeft", 514 }, { "PadRight", 515 }, { "PadStart", 516 }, { "PadBack", 517 }, { "PadLS", 518 }, { "PadRS", 519 },
            { "PadLB", 520 }, { "PadRB", 521 }, { "PadLT", 522 }, { "PadRT", 523 }, { "PadA", 524 }, { "PadB", 525 }, { "PadX", 526 }, { "PadY", 527 },
            { "F1", VK_F1 }, { "F2", VK_F2 }, { "F3", VK_F3 }, { "F4", VK_F4 }, { "F5", VK_F5 }, { "F6", VK_F6 }, { "F7", VK_F7 }, { "F8", VK_F8 }, { "F9", VK_F9 },
            { "F10", VK_F10 }, { "F11", VK_F11 }, { "F12", VK_F12 }, { "Delete", VK_DELETE }, { "Insert", VK_INSERT }, { "Home", VK_HOME }, { "End", VK_END },
            { "PageUp", VK_PRIOR }, { "PageDown", VK_NEXT }, { "Backspace", VK_BACK } };
        constexpr std::string_view kCharacters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    }

    std::span<const std::string_view> inputNames() noexcept
    {
        static const auto names = [] {
            std::array<std::string_view, std::size(kNames) + kCharacters.size()> n;
            for (usize i = 0; i < kCharacters.size(); ++i) n[i] = kCharacters.substr(i, 1);
            for (usize i = 0; i < std::size(kNames); ++i) n[kCharacters.size() + i] = kNames[i].name;
            return n;
        }();
        return names;
    }

    i32 inputCode(std::string_view name) noexcept
    {
        const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; };
        if (name.size() == 1) return static_cast<u8>(upper(name[0]));
        for (const Named& n : kNames)
            if (n.name.size() == name.size() && std::equal(name.begin(), name.end(), n.name.begin(), [&](char a, char b) { return upper(a) == upper(b); })) return n.code;
        return 0;
    }

    void InputState::noteDevice() noexcept
    {
        if (pad.down != 0 || pad.leftX != 0.0f || pad.leftY != 0.0f || pad.rightX != 0.0f || pad.rightY != 0.0f) usingPad = true;
        else if (rawDeltaX != 0.0f || rawDeltaY != 0.0f || std::find(keyPressed.begin(), keyPressed.end(), true) != keyPressed.end() || mousePressed[0] || mousePressed[1] || mousePressed[2]) usingPad = false;
    }
    const InputMap& InputState::actions() const noexcept { return map ? *map : InputMap::standard(); }

    bool InputState::named(std::string_view names, bool justPressed) const noexcept
    {
        while (!names.empty())
        {
            const usize bar = names.find('|');
            const std::string_view name = names.substr(0, bar);
            const i32 code = inputCode(name);
            names = bar == std::string_view::npos ? std::string_view{} : names.substr(bar + 1);
            if (code == 0)
            {
                if (actions().held(*this, name, justPressed)) return true;
                continue;
            }
            if (code < 256 ? (justPressed ? keyPressed : keyDown)[static_cast<usize>(code)]
                : code < 512 ? (justPressed ? mousePressed : mouseDown)[static_cast<usize>(code - 256)]
                : (((justPressed ? pad.pressed : pad.down) >> (code - 512)) & 1u) != 0) return true;
            if (given && actions().heldKey(*given, code, justPressed)) return true;  // T25.8
        }
        return false;
    }

    void AppWindow::applyCursor()
    {
        if (!m_focused) return;
        if (m_mouseLocked || m_cursor == CursorShape::Hidden)
        {
            SetCursor(nullptr);
            return;
        }
        LPCWSTR id = IDC_ARROW;
        switch (m_cursor)
        {
            case CursorShape::TextBeam:  id = IDC_IBEAM; break;
            case CursorShape::ResizeEW:  id = IDC_SIZEWE; break;
            case CursorShape::ResizeNS:  id = IDC_SIZENS; break;
            case CursorShape::ResizeAll: id = IDC_SIZEALL; break;
            case CursorShape::Hand:      id = IDC_HAND; break;
            default: break;
        }
        // Only touch the cursor while it is over our client area.
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(m_hwnd, &p);
        if (p.x >= 0 && p.y >= 0 && p.x < static_cast<LONG>(m_width) && p.y < static_cast<LONG>(m_height))
        {
            SetCursor(LoadCursorW(nullptr, id));
        }
    }

    void AppWindow::setMouseLocked(bool locked)
    {
        if (locked == m_mouseLocked) return;
        m_mouseLocked = locked;
        if (locked)
        {
            m_lockPoint = { static_cast<LONG>(m_input.mouseX), static_cast<LONG>(m_input.mouseY) };
            SetCapture(m_hwnd);
        }
        else
        {
            ReleaseCapture();
        }
    }

    void AppWindow::setTitle(const std::wstring& title) { SetWindowTextW(m_hwnd, title.c_str()); }

    void AppWindow::setFullscreen(bool on)
    {
        if (on == m_fullscreen) return;
        const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_STYLE));
        if (on)
        {
            MONITORINFO mi{ sizeof(mi) };
            if (!GetWindowPlacement(m_hwnd, &m_before) || !GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
            SetWindowLongPtrW(m_hwnd, GWL_STYLE, static_cast<LONG_PTR>((style - (style & static_cast<DWORD>(WS_OVERLAPPEDWINDOW))) | WS_POPUP));
            const RECT& r = mi.rcMonitor;
            SetWindowPos(m_hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        else
        {
            SetWindowLongPtrW(m_hwnd, GWL_STYLE, static_cast<LONG_PTR>((style - (style & static_cast<DWORD>(WS_POPUP))) | WS_OVERLAPPEDWINDOW));
            SetWindowPlacement(m_hwnd, &m_before);
            SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        m_fullscreen = on;
    }

    void AppWindow::resize(u32 width, u32 height)
    {
        RECT r{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(m_hwnd));
        SetWindowPos(m_hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    }

    void AppWindow::requestClose() { PostMessageW(m_hwnd, WM_CLOSE, 0, 0); }

    LRESULT CALLBACK AppWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_NCCREATE)
        {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            static_cast<AppWindow*>(cs->lpCreateParams)->m_hwnd = hwnd;
        }
        auto* self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT AppWindow::handle(UINT msg, WPARAM wp, LPARAM lp)
    {
        auto setButton = [this](MouseButton b, bool down, bool dbl = false) {
            const u8 i = static_cast<u8>(b);
            if (down && !m_input.mouseDown[i]) m_input.mousePressed[i] = true;
            if (!down && m_input.mouseDown[i]) m_input.mouseReleased[i] = true;
            m_input.mouseDown[i] = down;
            if (dbl) m_input.mouseDoubleClicked[i] = true;
            const bool any = m_input.mouseDown[0] || m_input.mouseDown[1] || m_input.mouseDown[2];
            if (any && GetCapture() != m_hwnd) SetCapture(m_hwnd);
            if (!any && !m_mouseLocked && GetCapture() == m_hwnd) ReleaseCapture();
        };

        switch (msg)
        {
            case WM_SIZE:
                m_minimized = (wp == SIZE_MINIMIZED);
                if (!m_minimized)
                {
                    const u32 w = (std::max)(1u, static_cast<u32>(LOWORD(lp)));
                    const u32 h = (std::max)(1u, static_cast<u32>(HIWORD(lp)));
                    if (w != m_width || h != m_height) m_resized = true;
                    m_width = w;
                    m_height = h;
                }
                return 0;
            case WM_DPICHANGED:
            {
                m_dpiScale = static_cast<f32>(HIWORD(wp)) / 96.0f;
                const RECT* r = reinterpret_cast<const RECT*>(lp);
                if (!m_fullscreen) SetWindowPos(m_hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            case WM_SETFOCUS:  m_focused = true; return 0;
            case WM_KILLFOCUS:
                m_focused = false;
                m_input.keyDown.fill(false);
                m_input.mouseDown.fill(false);
                return 0;
            case WM_SETCURSOR:
                if (LOWORD(lp) == HTCLIENT) { applyCursor(); return TRUE; }
                break;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
                if (wp < 256)
                {
                    m_input.keyDown[wp]    = true;
                    m_input.keyPressed[wp] = true;
                }
                if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;  // keep Alt+F4
                return 0;
            case WM_KEYUP:
            case WM_SYSKEYUP:
                if (wp < 256)
                {
                    m_input.keyDown[wp]     = false;
                    m_input.keyReleased[wp] = true;
                }
                return 0;
            case WM_CHAR:
            {
                const u32 c = static_cast<u32>(wp);
                if (c >= 0xD800 && c <= 0xDBFF) { m_highSurrogate = c; return 0; }
                if (c >= 0xDC00 && c <= 0xDFFF && m_highSurrogate)
                {
                    m_input.chars.push_back(0x10000 + ((m_highSurrogate - 0xD800) << 10) + (c - 0xDC00));
                    m_highSurrogate = 0;
                    return 0;
                }
                if (c >= 32 && c != 127) m_input.chars.push_back(c);
                return 0;
            }
            case WM_MOUSEMOVE:
                m_input.mouseX = static_cast<f32>(GET_X_LPARAM(lp));
                m_input.mouseY = static_cast<f32>(GET_Y_LPARAM(lp));
                return 0;
            case WM_LBUTTONDOWN:   setButton(MouseButton::Left, true); return 0;
            case WM_LBUTTONDBLCLK: setButton(MouseButton::Left, true, true); return 0;
            case WM_LBUTTONUP:     setButton(MouseButton::Left, false); return 0;
            case WM_RBUTTONDOWN:   setButton(MouseButton::Right, true); return 0;
            case WM_RBUTTONDBLCLK: setButton(MouseButton::Right, true, true); return 0;
            case WM_RBUTTONUP:     setButton(MouseButton::Right, false); return 0;
            case WM_MBUTTONDOWN:   setButton(MouseButton::Middle, true); return 0;
            case WM_MBUTTONDBLCLK: setButton(MouseButton::Middle, true, true); return 0;
            case WM_MBUTTONUP:     setButton(MouseButton::Middle, false); return 0;
            case WM_MOUSEWHEEL:
                m_input.wheel += static_cast<f32>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<f32>(WHEEL_DELTA);
                return 0;
            case WM_INPUT:
            {
                RAWINPUT ri{};
                UINT size = sizeof(ri);
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
                    ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
                {
                    m_input.rawDeltaX += static_cast<f32>(ri.data.mouse.lLastX);
                    m_input.rawDeltaY += static_cast<f32>(ri.data.mouse.lLastY);
                }
                break;
            }
            case WM_CLOSE:
                m_closed = true;
                return 0;
            case WM_DESTROY:
                return 0;
            default:
                break;
        }
        return DefWindowProcW(m_hwnd, msg, wp, lp);
    }

    void AppWindow::setClipboardText(const std::string& utf8)
    {
        if (!OpenClipboard(nullptr)) return;
        EmptyClipboard();
        const std::wstring w = toWide(utf8);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        if (mem)
        {
            std::memcpy(GlobalLock(mem), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        }
        CloseClipboard();
    }

    std::string AppWindow::clipboardText()
    {
        if (!OpenClipboard(nullptr)) return {};
        std::string out;
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
        {
            if (const auto* p = static_cast<const wchar_t*>(GlobalLock(h)))
            {
                out = toUtf8(p);
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
        return out;
    }

    std::optional<std::string> AppWindow::openFileDialog(const wchar_t* filter) const
    {
        wchar_t file[MAX_PATH]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner   = m_hwnd;
        ofn.lpstrFilter = filter;
        ofn.lpstrFile   = file;
        ofn.nMaxFile    = MAX_PATH;
        ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetOpenFileNameW(&ofn)) return std::nullopt;
        return toUtf8(file);
    }

    std::optional<std::string> AppWindow::folderDialog() const
    {
        Microsoft::WRL::ComPtr<IFileOpenDialog> d;
        Microsoft::WRL::ComPtr<IShellItem> item;
        FILEOPENDIALOGOPTIONS o{};
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d))) || FAILED(d->GetOptions(&o)) ||
            FAILED(d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR)) || FAILED(d->Show(m_hwnd)) || FAILED(d->GetResult(&item))) return std::nullopt;
        PWSTR path = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
        std::string out = toUtf8(path);
        CoTaskMemFree(path);
        return out;
    }

    std::optional<std::string> AppWindow::saveFileDialog(const wchar_t* filter, const wchar_t* defaultExt) const
    {
        wchar_t file[MAX_PATH]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner   = m_hwnd;
        ofn.lpstrFilter = filter;
        ofn.lpstrFile   = file;
        ofn.nMaxFile    = MAX_PATH;
        ofn.lpstrDefExt = defaultExt;
        ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetSaveFileNameW(&ofn)) return std::nullopt;
        return toUtf8(file);
    }
}

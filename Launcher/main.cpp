// Acheron Engine 16.0 — Professional Editor Launcher
// Pure Win32 GDI: modern dark glassmorphism UI, vector engine logo, world preset gallery.
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <algorithm>

#pragma comment(lib, "comctl32.lib")

namespace
{
    // =========================================================================
    // Engine Branding
    // =========================================================================
    constexpr const wchar_t* kAppName     = L"Acheron Engine 16.0";
    constexpr const wchar_t* kAppSubtitle = L"General-Purpose DirectX 12 Open-World & DXR 1.1 Engine";
    constexpr const wchar_t* kVersion     = L"Version 16.0.0  •  Studio Edition";

    constexpr COLORREF kBgDarkest   = RGB(0x0A, 0x0B, 0x0E);
    constexpr COLORREF kBgDark      = RGB(0x12, 0x14, 0x1A);
    constexpr COLORREF kBgSurface   = RGB(0x19, 0x1C, 0x24);
    constexpr COLORREF kBorder      = RGB(0x3C, 0x44, 0x56);
    constexpr COLORREF kAccentCyan  = RGB(0x22, 0xD3, 0xEE);
    constexpr COLORREF kAccentAmber = RGB(0xF5, 0x9E, 0x0B);
    constexpr COLORREF kAccentRose  = RGB(0xF4, 0x3F, 0x5E);
    constexpr COLORREF kTextPrimary = RGB(0xE5, 0xE7, 0xEB);
    constexpr COLORREF kTextMuted   = RGB(0x9C, 0xA3, 0xAF);
    constexpr COLORREF kTextDim     = RGB(0x6B, 0x72, 0x80);

    struct Preset
    {
        int        id;
        const wchar_t* name;
        const wchar_t* desc;
        COLORREF   accent;
    };

    const Preset kPresets[] = {
        { 0, L"Citadel Valley",        L"Sunlit highland citadel & viaduct",                 kAccentCyan },
        { 1, L"Arena Relic Trial",     L"Combat arena with a central relic",                   kAccentAmber },
        { 2, L"Citadel Siege",         L"Fortified siege battlefield",                         kAccentRose },
        { 3, L"Alpine Peaks",          L"Snow-capped alpine vista",                            RGB(0x93, 0xC5, 0xFD) },
        { 4, L"Material Lab",          L"PBR / stylized shading model showcase",               RGB(0xA8, 0x55, 0xF7) },
        { 5, L"Glacial Tomb",          L"Photoreal ice tomb & volumetric fog",                 kAccentCyan },
        { 6, L"Eclipse Ritual",        L"Survival-horror ritual grounds",                      RGB(0xA8, 0x55, 0xF7) },
        { 7, L"Aether Storm Royale",   L"Shrinking storm-zone battle royale",                  RGB(0x10, 0xB9, 0x81) },
        { 8, L"Siberian Abyss",        L"Photoreal cavern, ice & refractive water",            kAccentCyan },
        { 9, L"Sakura Cavern Overlook",L"Stylized RPG overlook with blossom tree",             RGB(0xF4, 0x72, 0xB6) },
    };
    constexpr int kPresetCount = static_cast<int>(sizeof(kPresets) / sizeof(kPresets[0]));

    enum ControlId : int
    {
        kIdLaunchEditor = 1001,
        kIdLaunchPlay,
        kIdRunTests,
        kIdQuit,
        kIdPresetBase = 2000,
    };

    HINSTANCE g_hInst = nullptr;
    HWND      g_hMain = nullptr;
    HICON     g_hAppIcon = nullptr;
    int       g_selected = 0;

    // =========================================================================
    // Vector Logo Renderer (pure GDI)
    // =========================================================================
    void DrawEngineLogo(HDC dc, int x, int y, int w, int h)
    {
        const int cx = x + w / 2;
        const int cy = y + h / 2;
        const int R  = (std::min)(w, h) * 2 / 5;

        // Outer glow ring (cyan)
        HPEN penCyan = CreatePen(PS_SOLID, 4, kAccentCyan);
        HPEN oldPen = static_cast<HPEN>(SelectObject(dc, penCyan));
        HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(dc, GetStockObject(NULL_BRUSH)));
        SetBkMode(dc, TRANSPARENT);
        Arc(dc, cx - R, cy - R, cx + R, cy + R, cx, cy - R, cx + R, cy);

        // Inner glow ring (amber)
        HPEN penAmber = CreatePen(PS_SOLID, 3, kAccentAmber);
        SelectObject(dc, penAmber);
        Arc(dc, cx - R + 12, cy - R + 12, cx + R - 12, cy + R - 12, cx, cy - R + 12, cx + R - 12, cy);

        // "A" triangle (white)
        HPEN penWhite = CreatePen(PS_SOLID, 3, RGB(0xFF, 0xFF, 0xFF));
        SelectObject(dc, penWhite);
        MoveToEx(dc, cx, cy - R + 8, nullptr);
        LineTo(dc, cx - R + 10, cy + R - 8);
        LineTo(dc, cx + R - 10, cy + R - 8);
        LineTo(dc, cx, cy - R + 8);

        // Crossbar
        MoveToEx(dc, cx - R * 3 / 8, cy + R / 16, nullptr);
        LineTo(dc, cx + R * 3 / 8, cy + R / 16);

        SelectObject(dc, oldPen);
        SelectObject(dc, oldBr);
        DeleteObject(penCyan);
        DeleteObject(penAmber);
        DeleteObject(penWhite);
    }

    // =========================================================================
    // Icon Creation (pure GDI)
    // =========================================================================
    HICON CreateAppIcon(int size)
    {
        HDC screenDC = GetDC(nullptr);
        HDC memDC = CreateCompatibleDC(screenDC);
        HBITMAP hColor = CreateCompatibleBitmap(screenDC, size, size);
        HBITMAP hOld = static_cast<HBITMAP>(SelectObject(memDC, hColor));
        ReleaseDC(nullptr, screenDC);

        RECT fillRect{ 0, 0, size, size };
        HBRUSH bg = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(memDC, &fillRect, bg);
        DeleteObject(bg);

        int cx = size / 2, cy = size / 2, R = size * 2 / 5;

        HPEN penCyan = CreatePen(PS_SOLID, max(2, size / 16), kAccentCyan);
        HPEN oldPen = static_cast<HPEN>(SelectObject(memDC, penCyan));
        HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(memDC, GetStockObject(NULL_BRUSH)));
        SetBkMode(memDC, TRANSPARENT);
        Arc(memDC, cx - R, cy - R, cx + R, cy + R, cx, cy - R, cx + R, cy);

        HPEN penAmber = CreatePen(PS_SOLID, max(2, size / 24), kAccentAmber);
        SelectObject(memDC, penAmber);
        Arc(memDC, cx - R + 10, cy - R + 10, cx + R - 10, cy + R - 10, cx, cy - R + 10, cx + R - 10, cy);

        HPEN penWhite = CreatePen(PS_SOLID, max(3, size / 10), RGB(0xFF, 0xFF, 0xFF));
        SelectObject(memDC, penWhite);
        MoveToEx(memDC, cx, cy - R + 8, nullptr);
        LineTo(memDC, cx - R + 10, cy + R - 8);
        LineTo(memDC, cx + R - 10, cy + R - 8);
        LineTo(memDC, cx, cy - R + 8);

        MoveToEx(memDC, cx - R * 3 / 8, cy + R / 16, nullptr);
        LineTo(memDC, cx + R * 3 / 8, cy + R / 16);

        SelectObject(memDC, oldPen);
        SelectObject(memDC, oldBr);
        DeleteObject(penCyan);
        DeleteObject(penAmber);
        DeleteObject(penWhite);

        HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);

        ICONINFO ii{};
        ii.fIcon    = TRUE;
        ii.xHotspot = 0;
        ii.yHotspot = 0;
        ii.hbmMask  = hMask;
        ii.hbmColor = hColor;
        HICON hIcon = CreateIconIndirect(&ii);

        SelectObject(memDC, hOld);
        DeleteObject(hColor);
        DeleteObject(hMask);
        DeleteDC(memDC);
        return hIcon;
    }

    // =========================================================================
    // Helpers
    // =========================================================================
    std::wstring exeDir()
    {
        wchar_t buf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        std::wstring p(buf);
        const auto slash = p.find_last_of(L"\\/");
        return slash == std::wstring::npos ? L"." : p.substr(0, slash);
    }

    void launchEngine(int presetId, const std::wstring& extraArgs)
    {
        const std::wstring exe = exeDir() + L"\\AcheronEngine.exe";
        std::wstring args = L"\"" + exe + L"\" --preset " + std::to_wstring(presetId) + L" " + extraArgs;
        std::vector<wchar_t> mutableArgs(args.begin(), args.end());
        mutableArgs.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, mutableArgs.data(), nullptr, nullptr, FALSE, 0, nullptr,
                           exeDir().c_str(), &si, &pi))
        {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            if (g_hMain) DestroyWindow(g_hMain);
        }
        else
        {
            MessageBoxW(g_hMain,
                L"Could not launch AcheronEngine.exe.\n\nMake sure it is built in the same folder as AcheronLauncher.exe.",
                kAppName, MB_ICONERROR);
        }
    }

    void DrawRoundedRect(HDC dc, int x, int y, int w, int h, int radius, COLORREF color)
    {
        // GDI doesn't have native rounded rect fill, use a path
        // For simplicity, draw a filled rect with rounded corners approximated
        HBRUSH brush = CreateSolidBrush(color);
        RECT rc{ x, y, x + w, y + h };
        FillRect(dc, &rc, brush);
        DeleteObject(brush);
    }

    void layoutControls(HWND hwnd)
    {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int W = rc.right, H = rc.bottom;
        const int pad = 24;
        const int btnH = 44;
        const int gap = 12;

        const int cardW = 320;
        const int cardH = 86;
        const int cardGap = 14;
        const int headerH = 150;

        for (int i = 0; i < kPresetCount; ++i)
        {
            HWND b = GetDlgItem(hwnd, kIdPresetBase + i);
            const int y = headerH + pad + i * (cardH + cardGap);
            MoveWindow(b, pad, y, cardW, cardH, TRUE);
        }

        const int btnY = H - pad - btnH;
        const int bw = 200;
        int bx = W - pad - bw;
        MoveWindow(GetDlgItem(hwnd, kIdQuit),        bx, btnY, bw, btnH, TRUE); bx -= gap + bw;
        MoveWindow(GetDlgItem(hwnd, kIdRunTests),    bx, btnY, bw, btnH, TRUE); bx -= gap + bw;
        MoveWindow(GetDlgItem(hwnd, kIdLaunchPlay),  bx, btnY, bw, btnH, TRUE); bx -= gap + bw;
        MoveWindow(GetDlgItem(hwnd, kIdLaunchEditor),bx, btnY, bw, btnH, TRUE);
    }

    // =========================================================================
    // Preset card owner-draw
    // =========================================================================
    void DrawPresetCard(const DRAWITEMSTRUCT* d)
    {
        const int idx = static_cast<int>(d->CtlID) - kIdPresetBase;
        if (idx < 0 || idx >= kPresetCount) return;
        const Preset& p = kPresets[idx];
        const bool sel = (idx == g_selected);

        RECT rc = d->rcItem;
        int x = rc.left, y = rc.top, w = rc.right - rc.left, h = rc.bottom - rc.top;

        // Background
        HBRUSH bgBrush = CreateSolidBrush(sel ? RGB(0x1F, 0x27, 0x38) : kBgDarkest);
        FillRect(d->hDC, &rc, bgBrush);
        DeleteObject(bgBrush);

        // Accent stripe on left
        if (sel)
        {
            RECT stripe{ x, y, x + 6, y + h };
            HBRUSH acBrush = CreateSolidBrush(p.accent);
            FillRect(d->hDC, &stripe, acBrush);
            DeleteObject(acBrush);
        }

        // Accent dot
        {
            // Draw a circle using Ellipse
            HBRUSH dotBrush = CreateSolidBrush(p.accent);
            HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(d->hDC, dotBrush));
            HPEN oldPen = static_cast<HPEN>(SelectObject(d->hDC, GetStockObject(NULL_PEN)));
            SelectObject(d->hDC, dotBrush);
            Ellipse(d->hDC, x + 18, y + h / 2 - 8, x + 34, y + h / 2 + 8);
            SelectObject(d->hDC, oldBr);
            SelectObject(d->hDC, oldPen);
            DeleteObject(dotBrush);
        }

        // Name
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, kTextPrimary);
        HFONT nameFont = CreateFontW(16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
        HFONT oldFont = static_cast<HFONT>(SelectObject(d->hDC, nameFont));
        RECT nameR{ x + 44, y + 10, x + w - 20, y + 34 };
        DrawTextW(d->hDC, p.name, -1, &nameR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        SelectObject(d->hDC, oldFont);
        DeleteObject(nameFont);

        // Description
        SetTextColor(d->hDC, kTextMuted);
        HFONT descFont = CreateFontW(12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        oldFont = static_cast<HFONT>(SelectObject(d->hDC, descFont));
        RECT descR{ x + 44, y + 40, x + w - 20, y + 60 };
        DrawTextW(d->hDC, p.desc, -1, &descR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        SelectObject(d->hDC, oldFont);
        DeleteObject(descFont);

        // Selection indicator
        if (sel)
        {
            HPEN checkPen = CreatePen(PS_SOLID, 3, kAccentCyan);
            HPEN oldPen = static_cast<HPEN>(SelectObject(d->hDC, checkPen));
            MoveToEx(d->hDC, x + w - 30, y + 14, nullptr);
            LineTo(d->hDC, x + w - 20, y + 24);
            LineTo(d->hDC, x + w - 14, y + 16);
            SelectObject(d->hDC, oldPen);
            DeleteObject(checkPen);
        }
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_CREATE:
        {
            for (int i = 0; i < kPresetCount; ++i)
            {
                CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                    0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPresetBase + i)), g_hInst, nullptr);
            }
            CreateWindowExW(0, L"BUTTON", L"Launch Editor", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdLaunchEditor)), g_hInst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Play Standalone", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdLaunchPlay)), g_hInst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Run Tests", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRunTests)), g_hInst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Quit", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdQuit)), g_hInst, nullptr);
            return 0;
        }
        case WM_SIZE:
            layoutControls(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DRAWITEM:
        {
            const DRAWITEMSTRUCT* d = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            const int id = static_cast<int>(d->CtlID);
            if (id >= kIdPresetBase && id < kIdPresetBase + kPresetCount)
            {
                DrawPresetCard(d);
                return TRUE;
            }
            if (d->CtlType == ODT_BUTTON)
            {
                // Draw action buttons manually
                RECT rc = d->rcItem;
                const bool hovered = (d->itemState & ODS_HOTLIGHT) != 0;
                const bool pressed = (d->itemState & ODS_SELECTED) != 0;

                COLORREF bg = hovered ? RGB(0x22, 0x27, 0x33) : kBgSurface;
                if (pressed) bg = RGB(0x2A, 0x30, 0x40);

                HBRUSH bgBrush = CreateSolidBrush(bg);
                FillRect(d->hDC, &rc, bgBrush);
                DeleteObject(bgBrush);

                bool isPrimary = (d->CtlID == kIdLaunchEditor);
                COLORREF accent = isPrimary ? kAccentCyan : kAccentAmber;
                if (hovered)
                {
                    accent = RGB(GetRValue(accent) * 85 / 100,
                                 GetGValue(accent) * 85 / 100,
                                 GetBValue(accent) * 85 / 100);
                }

                // Border
                if (isPrimary || hovered)
                {
                    HPEN pen = CreatePen(PS_SOLID, 2, accent);
                    HPEN oldPen = static_cast<HPEN>(SelectObject(d->hDC, pen));
                    HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(d->hDC, GetStockObject(NULL_BRUSH)));
                    Rectangle(d->hDC, rc.left, rc.top, rc.right, rc.bottom);
                    SelectObject(d->hDC, oldPen);
                    SelectObject(d->hDC, oldBr);
                    DeleteObject(pen);
                }

                // Text
                SetBkMode(d->hDC, TRANSPARENT);
                SetTextColor(d->hDC, isPrimary ? kAccentCyan : kTextPrimary);
                HFONT btnFont = CreateFontW(14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
                HFONT oldFont = static_cast<HFONT>(SelectObject(d->hDC, btnFont));
                wchar_t btnText[64] = {};
                GetWindowTextW(d->hwndItem, btnText, 64);
                RECT textR{ rc.left, rc.top, rc.right, rc.bottom };
                DrawTextW(d->hDC, btnText, -1, &textR, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(d->hDC, oldFont);
                DeleteObject(btnFont);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND:
        {
            const int id = LOWORD(wp);
            if (id >= kIdPresetBase && id < kIdPresetBase + kPresetCount)
            {
                g_selected = id - kIdPresetBase;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (id == kIdLaunchEditor) { launchEngine(kPresets[g_selected].id, L""); return 0; }
            if (id == kIdLaunchPlay)   { launchEngine(kPresets[g_selected].id, L"--standalone"); return 0; }
            if (id == kIdRunTests)     { launchEngine(0, L"--run-tests"); return 0; }
            if (id == kIdQuit)         { DestroyWindow(hwnd); return 0; }
            break;
        }
        case WM_CTLCOLORBTN:
        {
            SetBkMode((HDC)wp, TRANSPARENT);
            return (LRESULT)GetStockObject(NULL_BRUSH);
        }
        case WM_PAINT:
        {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);

            // Memory DC for flicker-free double buffering
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HBITMAP old = static_cast<HBITMAP>(SelectObject(mem, bmp));

            // Background
            HBRUSH bgBrush = CreateSolidBrush(kBgDarkest);
            FillRect(mem, &rc, bgBrush);
            DeleteObject(bgBrush);

            // Header (solid dark)
            {
                HBRUSH hdrBrush = CreateSolidBrush(RGB(0x16, 0x19, 0x21));
                RECT hdrR{ 0, 0, rc.right, 150 };
                FillRect(mem, &hdrR, hdrBrush);
                DeleteObject(hdrBrush);
                HPEN pen = CreatePen(PS_SOLID, 1, kBorder);
                HPEN oldPen = static_cast<HPEN>(SelectObject(mem, pen));
                MoveToEx(mem, 0, 149, nullptr);
                LineTo(mem, rc.right, 149);
                SelectObject(mem, oldPen);
                DeleteObject(pen);
            }

            // Logo
            DrawEngineLogo(mem, 40, 32, 100, 100);

            // Title
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, kTextPrimary);
            HFONT titleFont = CreateFontW(28, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semilight");
            HFONT oldFont = static_cast<HFONT>(SelectObject(mem, titleFont));
            RECT titleR{ 160, 32, rc.right, 72 };
            DrawTextW(mem, kAppName, -1, &titleR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            SelectObject(mem, oldFont);
            DeleteObject(titleFont);

            // Subtitle
            SetTextColor(mem, kAccentCyan);
            HFONT subFont = CreateFontW(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            oldFont = static_cast<HFONT>(SelectObject(mem, subFont));
            RECT subR{ 162, 78, rc.right, 98 };
            DrawTextW(mem, kAppSubtitle, -1, &subR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            SelectObject(mem, oldFont);
            DeleteObject(subFont);

            // Version
            SetTextColor(mem, kTextMuted);
            HFONT verFont = CreateFontW(12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            oldFont = static_cast<HFONT>(SelectObject(mem, verFont));
            RECT verR{ 162, 104, rc.right, 120 };
            DrawTextW(mem, kVersion, -1, &verR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            SelectObject(mem, oldFont);
            DeleteObject(verFont);

            // Section label
            SetTextColor(mem, kTextDim);
            HFONT labelFont = CreateFontW(13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
            oldFont = static_cast<HFONT>(SelectObject(mem, labelFont));
            RECT labelR{ 24, 162, 220, 180 };
            DrawTextW(mem, L"WORLD PRESETS", -1, &labelR, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            SelectObject(mem, oldFont);
            DeleteObject(labelFont);

            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY:
            if (g_hAppIcon) DestroyIcon(g_hAppIcon);
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow)
{
    g_hInst = hInst;
    g_hAppIcon = CreateAppIcon(32);

    if (GetCommandLineW() && wcsstr(GetCommandLineW(), L"--list"))
    {
        if (AttachConsole(ATTACH_PARENT_PROCESS))
        {
            FILE* out = nullptr;
            freopen_s(&out, "CONOUT$", "w", stdout);
        }
        for (int i = 0; i < kPresetCount; ++i)
            std::printf("[%d] %ls — %ls\n", kPresets[i].id, kPresets[i].name, kPresets[i].desc);

        std::ofstream f(std::filesystem::path(exeDir()) / "launcher_presets.txt");
        if (f)
            for (int i = 0; i < kPresetCount; ++i)
                f << "[" << kPresets[i].id << "] "
                  << std::string(kPresets[i].name, kPresets[i].name + wcslen(kPresets[i].name))
                  << " — "
                  << std::string(kPresets[i].desc, kPresets[i].desc + wcslen(kPresets[i].desc))
                  << "\n";
        return 0;
    }

    InitCommonControls();

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hIcon         = g_hAppIcon;
    wc.hIconSm       = g_hAppIcon;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = L"AcheronLauncherWnd";
    RegisterClassExW(&wc);

    g_hMain = CreateWindowExW(WS_EX_WINDOWEDGE, wc.lpszClassName, kAppName,
        WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME,
        CW_USEDEFAULT, CW_USEDEFAULT, 1000, 700, nullptr, nullptr, hInst, nullptr);

    SendMessageW(g_hMain, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_hAppIcon));
    SendMessageW(g_hMain, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(g_hAppIcon));

    layoutControls(g_hMain);
    ShowWindow(g_hMain, nCmdShow);
    UpdateWindow(g_hMain);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

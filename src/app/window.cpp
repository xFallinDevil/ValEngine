#include "app/window.h"
#include "engine/render/renderer.h"
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <windowsx.h>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

UiState ui;

static LRESULT CALLBACK windowProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // Releasing a key or button always goes to the interface: if the window closed before that (Esc, click on the weapon), it
    // thought the key was still down and the search erased or swallowed what was typed.
    const bool released = m == WM_KEYUP || m == WM_SYSKEYUP || m == WM_LBUTTONUP || m == WM_RBUTTONUP || m == WM_MBUTTONUP
        || m == WM_XBUTTONUP || m == WM_KILLFOCUS || m == WM_SETFOCUS;
    if (ui.ready && m == WM_CHAR && (l & (1 << 30)) && !ImGui::GetIO().WantTextInput)
        return 0;  // a key that was already held does not start a search
    if (ui.ready && m == WM_MOUSEMOVE && ui.renderer->isStretched()) {
        // from the window to the screen of the resolution in use
        const Renderer& r = *ui.renderer;
        l = MAKELPARAM(int(float(GET_X_LPARAM(l)) * r.screenWidth() / r.windowWidth()), int(float(GET_Y_LPARAM(l)) * r.screenHeight() / r.windowHeight()));
    }
    if (ui.ready && (ui.menuOpen || ui.shopOpen || ui.chatOpen || released) && ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_INPUT:
            {
                RAWINPUT ri;
                UINT n = sizeof ri;
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &ri, &n, sizeof(RAWINPUTHEADER)) != UINT(-1)
                    && ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                    ui.mouseX += ri.data.mouse.lLastX;
                    ui.mouseY += ri.data.mouse.lLastY;
                }
                break;
            }
        case WM_KEYDOWN:
            if (l & (1 << 30)) return 0;
            if (w == VK_ESCAPE) {
                if (ui.captureAction >= 0) ui.captureAction = -1;
                else if (ui.chatOpen) ui.chatOpen = false;
                else if (ui.holdsEscape) return 0;
                else if (ui.shopOpen) ui.shopOpen = false;
                else ui.menuOpen = !ui.menuOpen;
            }
            return 0;
        case WM_SYSKEYDOWN:
            if (w == VK_F4) break;
            return 0;  // Alt and F10 are keys like the others: they do not open the window menu
        case WM_SYSKEYUP:
        case WM_SYSCHAR:
            return 0;
        case WM_MOUSEWHEEL:
            ui.wheel[GET_WHEEL_DELTA_WPARAM(w) < 0]++;
            return 0;
        case WM_SETFOCUS:
            ui.focused = true;
            return 0;
        case WM_KILLFOCUS:
            ui.focused = false;
            ui.menuOpen = true;
            ui.shopOpen = ui.chatOpen = ui.holdsEscape = false;
            return 0;
        case WM_SIZE:
            if (ui.ready) ui.renderer->resize(LOWORD(l), HIWORD(l));
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT && !ui.menuOpen && !ui.shopOpen) {
                SetCursor(nullptr);
                return TRUE;
            }
            break;
        case WM_CLOSE:
            ui.quit = true;
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND createWindow(HINSTANCE instance, bool full) {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"ValEngine";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    return full ? CreateWindowExW(0, wc.lpszClassName, L"ValEngine", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX, 0, 0,
        GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), nullptr, nullptr, instance, nullptr)
        : CreateWindowExW(0, wc.lpszClassName, L"ValEngine", WS_OVERLAPPEDWINDOW, 80, 60, 1296, 759, nullptr, nullptr,
        instance, nullptr);
}

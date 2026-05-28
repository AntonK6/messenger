#include "common.h"
#include "apps.h"

// Launcher и WinMain: сначала выбираем роль приложения, потом запускаем стандартный Win32 message loop.
class Launcher {
    HWND wnd{};
public:
    void create() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = gInst;
        wc.lpszClassName = L"MessengerLauncher";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        wnd = CreateWindowW(wc.lpszClassName, L"Messenger", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 340, 160, nullptr, nullptr, gInst, this);
        ShowWindow(wnd, SW_SHOW);
    }
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_CREATE) {
            CreateWindowW(L"STATIC", L"Choose application role", WS_CHILD | WS_VISIBLE, 20, 18, 220, 24, h, nullptr, gInst, nullptr);
            CreateWindowW(L"BUTTON", L"Server", WS_CHILD | WS_VISIBLE, 20, 55, 130, 34, h, (HMENU)1, gInst, nullptr);
            CreateWindowW(L"BUTTON", L"Client", WS_CHILD | WS_VISIBLE, 170, 55, 130, 34, h, (HMENU)2, gInst, nullptr);
            return 0;
        }
        if (m == WM_COMMAND) {
            ShowWindow(h, SW_HIDE);
            if (LOWORD(w) == 1) createServerApp();
            if (LOWORD(w) == 2) createClientApp();
            return 0;
        }
        if (m == WM_DESTROY) PostQuitMessage(0);
        return DefWindowProcW(h, m, w, l);
    }
};

int WINAPI wWinMain(HINSTANCE h, HINSTANCE, PWSTR, int) {
    gInst = h;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    Launcher launcher;
    launcher.create();
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    WSACleanup();
    return 0;
}

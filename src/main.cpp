// LiteWallpaper, stage 1: a solid colour behind the desktop icons.
#include <windows.h>
#include <shellapi.h>

#include <cwchar>

#include "desktop.h"
#include "log.h"

namespace {

constexpr wchar_t kControllerClass[] = L"LiteWallpaper.Controller";
constexpr wchar_t kWallpaperClass[] = L"LiteWallpaper.Surface";
constexpr wchar_t kMutexName[] = L"Local\\LiteWallpaper.Instance";

constexpr UINT_PTR kAttachTimer = 1;
constexpr UINT kAttachDelayMs = 500;
constexpr int kMaxAttachAttempts = 60;  // Explorer can take a while to come back.

UINT g_taskbarCreated = 0;

class App {
public:
    bool Start(HINSTANCE instance);
    int Run();

private:
    static LRESULT CALLBACK ControllerProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK WallpaperProc(HWND, UINT, WPARAM, LPARAM);

    void ScheduleAttach();
    void OnAttachTimer();
    bool Attach();
    void Detach();

    HINSTANCE instance_ = nullptr;
    HWND controller_ = nullptr;
    HWND wallpaper_ = nullptr;
    DesktopHost host_;
    int attempts_ = 0;
    bool exiting_ = false;
};

App g_app;

bool App::Start(HINSTANCE instance) {
    instance_ = instance;
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = instance;
    wc.lpfnWndProc = ControllerProc;
    wc.lpszClassName = kControllerClass;
    if (!RegisterClassExW(&wc)) return false;

    wc.lpfnWndProc = WallpaperProc;
    wc.lpszClassName = kWallpaperClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) return false;

    // A hidden top-level window: message-only windows do not get broadcasts such as TaskbarCreated.
    controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, kControllerClass, L"LiteWallpaper", WS_POPUP, 0, 0, 0, 0, nullptr,
                                  nullptr, instance, nullptr);
    if (!controller_) return false;

    if (!Attach()) ScheduleAttach();
    return true;
}

int App::Run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void App::ScheduleAttach() {
    if (exiting_) return;
    attempts_ = 0;
    SetTimer(controller_, kAttachTimer, kAttachDelayMs, nullptr);
}

void App::OnAttachTimer() {
    if (Attach()) {
        KillTimer(controller_, kAttachTimer);
    } else if (++attempts_ >= kMaxAttachAttempts) {
        KillTimer(controller_, kAttachTimer);
        Log(L"Gave up looking for the desktop; will try again when Explorer restarts");
    }
}

bool App::Attach() {
    const DesktopHost host = FindDesktopHost();
    if (!host) return false;

    if (wallpaper_ && GetAncestor(wallpaper_, GA_PARENT) != host.parent) Detach();
    host_ = host;
    if (!wallpaper_) {
        // Layered at full opacity: Progman has no redirection surface of its own on newer
        // Windows 11 builds, so a plain child would not be drawn.
        wallpaper_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, kWallpaperClass, L"",
                                     WS_CHILD | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, 0, 0, host.parent, nullptr,
                                     instance_, nullptr);
        if (!wallpaper_) {
            Log(L"Creating the wallpaper window failed: %lu", GetLastError());
            return false;
        }
        if (!SetLayeredWindowAttributes(wallpaper_, 0, 255, LWA_ALPHA)) {
            Log(L"SetLayeredWindowAttributes failed: %lu", GetLastError());
        }
    }

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) return false;
    if (!PlaceWallpaper(host_, wallpaper_, mi.rcMonitor)) return false;

    Log(L"Attached: layout=%s parent=%p icons=%p worker=%p rect=(%ld,%ld)-(%ld,%ld)",
        host.layout == DesktopHost::Layout::ProgmanChild ? L"Progman child" : L"sibling WorkerW", host.parent,
        host.icons, host.worker, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom);
    return true;
}

void App::Detach() {
    if (HWND window = wallpaper_) {
        wallpaper_ = nullptr;  // Cleared first so WM_NCDESTROY is not taken for a lost desktop.
        DestroyWindow(window);
    }
    RestoreDesktop(host_);
    host_ = {};
}

LRESULT CALLBACK App::ControllerProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == g_taskbarCreated && g_taskbarCreated != 0) {
        Log(L"Explorer restarted");
        g_app.ScheduleAttach();
        return 0;
    }
    switch (message) {
        case WM_TIMER:
            if (wParam == kAttachTimer) g_app.OnAttachTimer();
            return 0;
        case WM_DISPLAYCHANGE:
            g_app.ScheduleAttach();
            return 0;
        case WM_ENDSESSION:
            if (wParam) DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            g_app.exiting_ = true;
            g_app.Detach();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK App::WallpaperProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            if (HDC dc = BeginPaint(window, &ps)) {
                SetDCBrushColor(dc, RGB(0, 150, 136));
                FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                EndPaint(window, &ps);
            }
            return 0;
        }
        case WM_NCDESTROY:
            if (window == g_app.wallpaper_) {
                // Explorer took the parent window down with it.
                g_app.wallpaper_ = nullptr;
                g_app.host_ = {};
                Log(L"Desktop window was destroyed; reattaching");
                g_app.ScheduleAttach();
            }
            break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool HasArgument(const wchar_t* wanted) {
    int count = 0;
    wchar_t** args = CommandLineToArgvW(GetCommandLineW(), &count);
    bool found = false;
    for (int i = 1; args && i < count; ++i) found |= wcscmp(args[i], wanted) == 0;
    LocalFree(args);
    return found;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (HasArgument(L"--exit")) {
        if (HWND running = FindWindowW(kControllerClass, nullptr)) PostMessageW(running, WM_CLOSE, 0, 0);
        return 0;
    }

    // Never cover the desktop unless the user asked for something to be shown on it.
    if (!HasArgument(L"--test-color")) {
        Log(L"No wallpaper chosen; leaving the desktop alone");
        MessageBoxW(nullptr,
                    L"No video is selected, so your desktop was left as it is.\n\n"
                    L"This early version cannot play videos yet.",
                    L"LiteWallpaper", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }

    Log(L"LiteWallpaper %s started", APP_VERSION);
    int result = 1;
    if (g_app.Start(instance)) {
        result = g_app.Run();
    } else {
        Log(L"Startup failed: %lu", GetLastError());
    }
    Log(L"LiteWallpaper stopped");
    CloseHandle(mutex);
    return result;
}

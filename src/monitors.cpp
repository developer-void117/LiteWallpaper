#include "monitors.h"

#include <dwmapi.h>

#include <algorithm>
#include <cwchar>

namespace {

BOOL CALLBACK AddMonitor(HMONITOR handle, HDC, LPRECT, LPARAM param) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(handle, &info)) return TRUE;
    Monitor m;
    m.handle = handle;
    m.rect = info.rcMonitor;
    DISPLAY_DEVICEW device{sizeof(device)};
    m.id = EnumDisplayDevicesW(info.szDevice, 0, &device, EDD_GET_DEVICE_INTERFACE_NAME) && device.DeviceID[0]
               ? device.DeviceID
               : info.szDevice;
    // "\\.\DISPLAY2" -> "Display 2", the number Windows uses for the adapter output.
    const wchar_t* digits = wcspbrk(info.szDevice, L"0123456789");
    m.name = std::wstring(L"Display ") + (digits ? digits : L"?");
    reinterpret_cast<std::vector<Monitor>*>(param)->push_back(std::move(m));
    return TRUE;
}

bool CanCover(HWND window) {
    if (!IsWindowVisible(window) || IsIconic(window)) return false;

    const LONG_PTR ex = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (ex & (WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW)) return false;  // Overlays and helper windows.
    if (ex & WS_EX_LAYERED) {
        BYTE alpha = 0;
        DWORD flags = 0;
        // Fails for windows with per-pixel transparency, which are overlays too.
        if (!GetLayeredWindowAttributes(window, nullptr, &alpha, &flags)) return false;
        if ((flags & LWA_COLORKEY) || ((flags & LWA_ALPHA) && alpha < 255)) return false;
    }

    DWORD cloaked = 0;  // Hidden by DWM: suspended store apps, other virtual desktops.
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;

    wchar_t name[64] = L"";
    GetClassNameW(window, name, ARRAYSIZE(name));
    return wcscmp(name, L"Progman") != 0 && wcscmp(name, L"WorkerW") != 0;
}

struct Search {
    const std::vector<Monitor>& monitors;
    std::vector<HWND> covering;
};

BOOL CALLBACK CheckWindow(HWND window, LPARAM param) {
    auto& search = *reinterpret_cast<Search*>(param);
    if (!CanCover(window)) return TRUE;

    RECT r{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
        !GetWindowRect(window, &r)) {
        return TRUE;
    }
    const HMONITOR maximizedOn = IsZoomed(window) ? MonitorFromWindow(window, MONITOR_DEFAULTTONULL) : nullptr;
    for (size_t i = 0; i < search.monitors.size(); ++i) {
        const Monitor& m = search.monitors[i];
        const bool fills = r.left <= m.rect.left && r.top <= m.rect.top && r.right >= m.rect.right &&
                           r.bottom >= m.rect.bottom;
        if (!search.covering[i] && (fills || maximizedOn == m.handle)) search.covering[i] = window;
    }
    return std::find(search.covering.begin(), search.covering.end(), nullptr) != search.covering.end();
}

}  // namespace

std::vector<Monitor> ListMonitors() {
    std::vector<Monitor> monitors;
    EnumDisplayMonitors(nullptr, nullptr, AddMonitor, reinterpret_cast<LPARAM>(&monitors));
    std::sort(monitors.begin(), monitors.end(), [](const Monitor& a, const Monitor& b) { return a.name < b.name; });
    return monitors;
}

std::vector<HWND> FindCoveringWindows(const std::vector<Monitor>& monitors) {
    Search search{monitors, std::vector<HWND>(monitors.size(), nullptr)};
    if (!monitors.empty()) EnumWindows(CheckWindow, reinterpret_cast<LPARAM>(&search));
    return search.covering;
}

#include "desktop.h"

#include "log.h"

namespace {

// Undocumented Progman message that makes Explorer create the wallpaper WorkerW.
constexpr UINT kSpawnWorker = 0x052C;

DesktopHost Inspect(HWND progman) {
    DesktopHost host;
    if (HWND icons = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr)) {
        // Without a WorkerW child, Explorer has not finished splitting the desktop.
        if (HWND worker = FindWindowExW(progman, nullptr, L"WorkerW", nullptr)) {
            host = {DesktopHost::Layout::ProgmanChild, progman, icons, worker};
        }
        return host;
    }
    for (HWND top = nullptr; (top = FindWindowExW(nullptr, top, L"WorkerW", nullptr)) != nullptr;) {
        HWND icons = FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr);
        if (!icons) continue;
        // FindWindowEx searches down the z-order, so this is the WorkerW behind the icons.
        if (HWND worker = FindWindowExW(nullptr, top, L"WorkerW", nullptr)) {
            host = {DesktopHost::Layout::SiblingWorker, worker, icons, worker};
        }
        break;
    }
    return host;
}

}  // namespace

DesktopHost FindDesktopHost() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return {};

    DesktopHost host = Inspect(progman);
    if (!host) {
        DWORD_PTR result = 0;
        if (!SendMessageTimeoutW(progman, kSpawnWorker, 0xD, 0x1, SMTO_ABORTIFHUNG, 1000, &result)) {
            Log(L"Progman did not answer 0x052C (error %lu)", GetLastError());
        }
        host = Inspect(progman);
    }
    return host;
}

bool PlaceWallpaper(const DesktopHost& host, HWND window, const RECT& screenRect) {
    // Child coordinates start at the parent's origin, which is the top-left of the
    // virtual screen and so can be negative.
    RECT r = screenRect;
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(nullptr, host.parent, reinterpret_cast<POINT*>(&r), 2) && GetLastError() != ERROR_SUCCESS) {
        Log(L"MapWindowPoints failed: %lu", GetLastError());
        return false;
    }

    const bool besideIcons = host.layout == DesktopHost::Layout::ProgmanChild;
    if (!SetWindowPos(window, besideIcons ? host.icons : HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                      SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
        Log(L"SetWindowPos failed: %lu", GetLastError());
        return false;
    }
    if (besideIcons) {
        // Explorer normally keeps WorkerW last, but nothing guarantees it.
        bool workerBelow = false;
        for (HWND w = window; (w = GetWindow(w, GW_HWNDNEXT)) != nullptr;) workerBelow |= w == host.worker;
        if (!workerBelow) {
            SetWindowPos(host.worker, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }
    return true;
}

void RestoreDesktop(const DesktopHost& host) {
    // Only a repaint. Resetting the wallpaper through SystemParametersInfo would break
    // slideshows and per-monitor pictures.
    if (host && IsWindow(host.worker)) {
        RedrawWindow(host.worker, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
}

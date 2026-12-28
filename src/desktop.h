#pragma once
#include <windows.h>

// Where a wallpaper window has to live to appear behind the desktop icons.
struct DesktopHost {
    enum class Layout {
        None,
        SiblingWorker,  // Icons are in a top-level WorkerW; we go in the next WorkerW.
        ProgmanChild,   // Icons and WorkerW are both children of Progman; we go between them.
    };
    Layout layout = Layout::None;
    HWND parent = nullptr;  // The window that becomes our parent.
    HWND icons = nullptr;   // SHELLDLL_DefView.
    HWND worker = nullptr;  // The WorkerW that draws the normal wallpaper.

    explicit operator bool() const { return layout != Layout::None; }
};

// Asks Explorer to split the icons from the wallpaper, then inspects the result.
DesktopHost FindDesktopHost();

// Positions a wallpaper window (a child of host.parent) over screenRect, given in
// physical virtual-screen pixels, and puts it at the right depth.
bool PlaceWallpaper(const DesktopHost& host, HWND window, const RECT& screenRect);

// Repaints the normal wallpaper after our windows are gone.
void RestoreDesktop(const DesktopHost& host);

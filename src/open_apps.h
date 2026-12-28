#pragma once
#include <windows.h>

#include <string>
#include <vector>

struct OpenApp {
    std::wstring exe;   // "game.exe"
    std::wstring name;  // What the app calls itself, for showing in a menu.
};

// Apps that have a window right now, sorted by name. Leaves out Windows' own shell and this app.
std::vector<OpenApp> ListOpenApps();

// Visible windows of the given exe names that are not minimized.
std::vector<HWND> FindAppWindows(const std::vector<std::wstring>& exes);

// The exe name of the program a window belongs to, or empty.
std::wstring AppOf(HWND window);

// "game.exe" -> "game"
std::wstring AppTitle(const std::wstring& exe);

// False for programs the wallpaper must not pause for, because they are always open.
bool CanPauseFor(const std::wstring& exe);

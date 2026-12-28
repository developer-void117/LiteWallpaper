#pragma once
#include <windows.h>

#include <string>
#include <vector>

struct Monitor {
    std::wstring id;    // Device path of the display: stable across restarts and re-plugging.
    std::wstring name;  // "Display 1"
    RECT rect{};        // Physical pixels; can be negative.
    HMONITOR handle = nullptr;
};

std::vector<Monitor> ListMonitors();

// One entry per monitor: the fullscreen or maximized window covering it, or null.
std::vector<HWND> FindCoveringWindows(const std::vector<Monitor>& monitors);

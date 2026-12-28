#pragma once
#include <windows.h>

#include <vector>

// Colors taken from a wallpaper's thumbnail, so the window matches what is on the desktop.
struct Mood {
    static constexpr UINT kWidth = 160;
    static constexpr UINT kHeight = 90;
    bool colorful = false;     // False for grey pictures, which keep the app's own accent.
    float hue = 0, hue2 = 0;   // 0 to 1.
    std::vector<BYTE> blurred;  // kWidth x kHeight BGRA, a soft blur of the picture.
};

Mood ReadMood(const std::vector<BYTE>& bgra, UINT width, UINT height);
UINT32 HslToRgb(float hue, float saturation, float lightness);

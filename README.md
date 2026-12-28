# LiteWallpaper

A small live wallpaper app for Windows 11, written in C++20 and Win32. It is in development.

**[Download LiteWallpaper.exe](https://github.com/developer-void117/LiteWallpaper/releases/latest/download/LiteWallpaper.exe)**

It cannot play videos yet. Opening it shows a message and leaves your wallpaper alone.

For development, `LiteWallpaper.exe --test-color` shows a solid color behind the desktop icons, and `LiteWallpaper.exe --exit` removes it.

## Build

Needs Visual Studio 2022 Build Tools with the C++ x64 tools, a Windows 11 SDK and CMake. Run `build.cmd`, which creates `build\LiteWallpaper.exe`.

# LiteWallpaper

A small live wallpaper app for Windows 11, written in C++20 and Win32. It is in development.

**[Download LiteWallpaper.exe](https://github.com/developer-void117/LiteWallpaper/releases/latest/download/LiteWallpaper.exe)**

Stage 1 of 5 works: a solid color is shown behind the desktop icons. It cannot play videos yet.

To close it, run `LiteWallpaper.exe --exit` or end LiteWallpaper in Task Manager. Your normal wallpaper comes back.

## Build

Needs Visual Studio 2022 Build Tools with the C++ x64 tools, a Windows 11 SDK and CMake. Run `build.cmd`, then start `build\LiteWallpaper.exe`. Close it with `build\LiteWallpaper.exe --exit`.

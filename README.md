# LiteWallpaper

Plays a looping, silent video behind your Windows 11 desktop icons, using as little CPU, GPU and RAM as possible. Written in C++20 and Win32.

**[Download LiteWallpaper.exe](https://github.com/developer-void117/LiteWallpaper/releases/latest/download/LiteWallpaper.exe)**

Open the file and choose **Install**. That adds a Desktop and Start menu shortcut and needs no administrator rights. The file is not code-signed, so Windows may show a warning: choose **More info**, then **Run anyway**.

## Use

- **Set a wallpaper:** click one in the window, drop an MP4 onto it, or use **Select wallpaper**. Your desktop is not touched until you do.
- **Your videos:** choose **Select folder** to list all the H.264 MP4 files in a folder and its subfolders. None is selected by default. Files are only read, never changed.
- **Go back to your normal wallpaper:** click **Remove**.
- **Close:** closing the window keeps the wallpaper playing. **Exit app**, or **Exit** in the tray menu, stops everything.
- **Update:** **Settings > Check for updates**. The app never goes online unless you click it.
- **Uninstall:** Windows **Settings > Apps > Installed apps**. Your videos are kept.

The video pauses when a maximized or fullscreen window covers it, when the PC is locked or asleep, when the display is off, and on battery (this one can be turned off). After a minute out of sight, its memory is freed too.

Videos loop without a gap: the decoder gets one endless stream instead of restarting. The window takes its colors from your wallpaper and works with a keyboard and screen readers.

## Measured usage

Ryzen 7 7800X3D, RTX 4070 Ti SUPER, Windows 11 build 26300, 2560x1440 monitor, app window closed. Samples of 10 to 14 seconds.

| Video (H.264) | CPU, all cores | RAM (working set) | GPU video decoder | GPU memory |
|---|---|---|---|---|
| 1080p, 30 fps | 0.5% | 93 MB | 4% | 79 MB |
| 1440p, 60 fps | 0.9% | 121 MB | 16% | 134 MB |
| 4K, 60 fps | 0.9% | 161 MB | 35% | 275 MB |
| Covered for a minute | about 0% | 42 to 55 MB | 0% | 0 MB |

This does not include the work Windows' own compositor does to show the frames. A 4K video on a smaller monitor costs more and looks about the same, so prefer one that matches your monitor.

## Not tested

- More than one monitor, mixed scaling, and plugging monitors in or out
- Running on battery, sleep, and the display turning off
- A real Explorer restart, lock or graphics driver reset (only simulated)
- The older desktop layout used before Windows 11 24H2
- Playing for many hours (tested for 10 minutes, about 600 loops)

## Build

Needs Visual Studio 2022 Build Tools with the C++ x64 tools, a Windows 11 SDK and CMake. Run `build.cmd`, which creates `build\LiteWallpaper.exe`. Options: `--portable` skips the install question, `--background` starts without the window, `--exit` closes a running copy.

Settings, thumbnails (up to 20 MB) and a small log are in `%LOCALAPPDATA%\LiteWallpaper`. `python tools/make_icon.py` redraws the icon.

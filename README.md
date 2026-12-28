# LiteWallpaper

Plays a looping, silent video behind your Windows 11 desktop icons, using as little CPU, GPU and RAM as possible. Written in C++20 and Win32.

**[Download LiteWallpaper.exe](https://github.com/developer-void117/LiteWallpaper/releases/latest/download/LiteWallpaper.exe)**

Open the file and choose **Install**. That adds a Desktop and Start menu shortcut and needs no administrator rights. The file is not code-signed, so Windows may show a warning: choose **More info**, then **Run anyway**.

## Use

- **Set a wallpaper:** click a video in the window, or **Choose video** for a file anywhere on your PC. Your desktop is not touched until you do.
- **Your videos:** put H.264 MP4 files in `Videos\LiteWallpaper`, or pick another folder in **Settings**. Files are only read, never changed.
- **Go back to your normal wallpaper:** click **Remove**.
- **Close:** closing the window keeps the wallpaper playing. **Exit app**, or **Exit** in the tray menu, stops everything.
- **Update:** **Settings > Check for updates**. The app never goes online unless you click it.
- **Uninstall:** Windows **Settings > Apps > Installed apps**. Your videos are kept.

The video pauses when a maximized or fullscreen window covers it, when the PC is locked or asleep, when the display is off, and on battery (this one can be turned off).

## Measured usage

Release build, one 1080p30 H.264 video on a 2560x1440 monitor, window closed. Ryzen 7 7800X3D, RTX 4070 Ti SUPER, Windows 11 build 26300. Samples of 12 to 14 seconds.

| | Playing | Paused |
|---|---|---|
| CPU (all cores) | 0.08% | 0.02% |
| RAM (working set) | 89 MB | 106 MB |
| GPU video decoder | 7% | 0% |
| GPU 3D | 0.1% | 0% |
| GPU memory | 79 MB | 79 MB |

This does not include the work Windows' own compositor does to show the frames.

## Not tested

- More than one monitor, mixed scaling, and plugging monitors in or out
- Running on battery, sleep, and the display turning off
- A real Explorer restart, lock or graphics driver reset (only simulated)
- The older desktop layout used before Windows 11 24H2
- Installing an update from inside the app
- Playing for many hours

## Build

Needs Visual Studio 2022 Build Tools with the C++ x64 tools, a Windows 11 SDK and CMake. Run `build.cmd`, which creates `build\LiteWallpaper.exe`. Options: `--portable` skips the install question, `--background` starts without the window, `--exit` closes a running copy.

Settings, thumbnails (up to 20 MB) and a small log are in `%LOCALAPPDATA%\LiteWallpaper`. `python tools/make_icon.py` redraws the icon.

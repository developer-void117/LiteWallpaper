# LiteWallpaper

Plays a looping, silent video behind your Windows 11 desktop icons, using as little CPU, GPU and RAM as possible. Written in C++20 and Win32.

**[Download LiteWallpaper.exe](https://github.com/developer-void117/LiteWallpaper/releases/latest/download/LiteWallpaper.exe)**

Open the file and choose **Install**. That adds a Desktop and Start menu shortcut and needs no administrator rights. The file is not code-signed, so Windows may show a warning: choose **More info**, then **Run anyway**.

## Use

- **Set a wallpaper:** click one in the window, drop an MP4 onto it, or use **Select wallpaper**. Your desktop is not touched until you do.
- **Your videos:** choose **Select folder** to list all the H.264 MP4 files in a folder and its subfolders. None is selected by default. Files are only read, never changed.
- **Tidy the list:** the X on a card removes that video from the list. The file is not deleted, and **Settings > Wallpaper folder** can show it again.
- **Go back to your normal wallpaper:** click **Remove**.
- **Pause or resume from anywhere:** press **Ctrl + Alt + P**. You can turn this off in **Settings**.
- **Close:** closing the window keeps the wallpaper playing. **Exit app**, or **Exit** in the tray menu, stops everything.
- **Update:** **Settings > Check for updates**. The app never goes online unless you click it.
- **Uninstall:** Windows **Settings > Apps > Installed apps**. Your videos are kept.

The video pauses when a maximized or fullscreen window covers it, when the PC is locked or asleep, when the display is off, and on a laptop running on battery (this one can be turned off). After a minute out of sight, its memory is freed too.

To pause for an app that does not fill the screen, such as a game in a window, choose it in **Settings > Pause for apps**. The video pauses while that app has a window open that is not minimized.

Videos loop without a gap. The window takes its colors from your wallpaper and works with a keyboard and screen readers.

## Power use

A video with more pixels than your monitor wastes power, so the app makes a copy that fits, once, and plays that. Your own file is only read. Choose in **Settings > Power use**:

- **Original:** plays the file as it is.
- **Balanced** (default): makes a copy if the video is larger than your monitor.
- **Lowest:** also limits videos to about 30 fps.

A 12-second 4K clip took about 4 seconds to convert. Copies are kept in `%LOCALAPPDATA%\LiteWallpaper\optimized`, up to about 1 GB in total, and the oldest are deleted first. Very long videos are played as they are.

## Measured usage

Ryzen 7 7800X3D, RTX 4070 Ti SUPER, Windows 11 build 26300, 2560x1440 monitor, app window closed. CPU is from exact processor cycles over 5 seconds, as a share of all cores.

| Video (H.264) | CPU | RAM (working set) | GPU video decoder | GPU memory |
|---|---|---|---|---|
| 4K, 60 fps, version 0.3.0 | 0.9% | 170 MB | 38% | 275 MB |
| 4K, 60 fps, Balanced | 0.2% | 82 MB | 19% | 90 MB |
| 4K, 60 fps, Lowest | 0.1% | 81 MB | 11% | 90 MB |
| 1440p, 60 fps, Balanced | 0.2% | 103 MB | 18% | 106 MB |
| 1080p, 30 fps, Balanced | 0.1% | 110 MB | 5% | 62 MB |

With the 4K video, the whole graphics card drew about 31 W in 0.3.0 and 22 W with Balanced, against 16 W with no test running. This does not include the CPU work Windows' own compositor does to show the frames.

## Not tested

- More than one monitor, mixed scaling, and plugging monitors in or out
- Running on battery, sleep, and the display turning off
- A real Explorer restart, lock or graphics driver reset (only simulated)
- AMD and Intel graphics cards
- The older desktop layout used before Windows 11 24H2
- Playing for many hours (tested for 5 minutes, about 300 loops)

## Build

Needs Visual Studio 2022 Build Tools with the C++ x64 tools, a Windows 11 SDK and CMake. Run `build.cmd`, which creates `build\LiteWallpaper.exe`. Options: `--portable` skips the install question, `--background` starts without the window, `--exit` closes a running copy.

Settings, thumbnails (up to 20 MB), the smaller copies and a small log are in `%LOCALAPPDATA%\LiteWallpaper`. `python tools/make_icon.py` redraws the icon.

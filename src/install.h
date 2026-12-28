#pragma once
#include <string>

// Per-user install: a copy in %LOCALAPPDATA%\Programs\LiteWallpaper, Desktop and
// Start menu shortcuts, and an entry in Settings > Apps. No administrator rights.
bool RunningInstalledCopy();
bool Install(std::wstring& error);
bool StartInstalledCopy();

// Removes everything Install made, plus settings, log and thumbnails. Never videos.
void Uninstall();

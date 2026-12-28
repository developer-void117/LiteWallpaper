#pragma once
#include <string>

// Per-user install: a copy in %LOCALAPPDATA%\Programs\Livescape, Desktop and
// Start menu shortcuts, and an entry in Settings > Apps. No administrator rights.
bool RunningInstalledCopy();
bool Install(std::wstring& error);
bool StartInstalledCopy(bool background = false);

// The app had another name before 0.9.0. These move an installed copy of it to the new name,
// with its settings, shortcuts and startup entry.
bool OldInstallExists();
bool RunningOldInstall();
bool ReplaceOldInstall(std::wstring& error);
void DeleteOldInstall();
void CopyOldSettings();  // For when moving failed: keeps the wallpaper and choices.

// Removes everything Install made, plus settings, log and thumbnails. Never videos.
void Uninstall();

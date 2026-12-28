#pragma once
#include <windows.h>

#include <string>

struct UpdateResult {
    enum class Kind { UpToDate, Available, Installed, Failed };
    Kind kind = Kind::Failed;
    std::wstring version;
    std::wstring url;
    std::wstring sha256;
    std::wstring message;  // For Failed.
};

// The only code that uses the network, and only after the user clicks the button.
// Both run in the background and post WM_APP_UPDATE to `window`.
void CheckForUpdate(HWND window);
void InstallUpdate(HWND window, const UpdateResult& update);

// Starts the exe that InstallUpdate put in place; it waits for this process to end.
bool StartUpdatedApp();
void DeleteOldVersion();

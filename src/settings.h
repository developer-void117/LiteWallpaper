#pragma once
#include <map>
#include <string>
#include <vector>

#include "optimizer.h"

enum class Fit { Fill, Fit, Stretch };

struct Settings {
    std::wstring video;                              // Shown on every monitor without its own entry.
    std::map<std::wstring, std::wstring> perMonitor;  // Monitor id -> video.
    Fit fit = Fit::Fill;
    Power power = Power::Balanced;
    bool pauseOnBattery = true;
    bool pauseWhenCovered = true;  // Only changeable in the file.
    bool shortcut = true;          // Ctrl + Alt + P pauses and resumes.
    std::vector<std::wstring> pauseApps;  // Exe names. The video pauses while one has a window open.
    std::vector<std::wstring> hidden;     // Videos in the folder that the user does not want listed.
    bool trayHintShown = false;
    std::wstring folder;           // Empty until the user selects one.

    bool damaged = false;          // The file could not be read. Not saved.

    static Settings Load();
    bool Save() const;

    // The video a monitor should show, or empty for none.
    std::wstring VideoFor(const std::wstring& monitorId) const;
};

// The "start with Windows" entry under HKCU\...\Run. Off if it was disabled in Task Manager.
bool StartsWithWindows();
bool SetStartWithWindows(bool enabled);
// Makes an existing entry start `exe`. Leaves it disabled if it was.
void PointStartEntryAt(const std::wstring& exe);
// Points an existing entry at this exe if the file was moved.
void RefreshStartEntry();

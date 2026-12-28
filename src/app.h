#pragma once
#include <windows.h>

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "desktop.h"
#include "monitors.h"
#include "optimizer.h"
#include "player.h"
#include "settings.h"
#include "updater.h"

class MainWindow;

inline constexpr wchar_t kControllerClass[] = APP_ID L".Controller";

// Owns the wallpaper windows, decides when video plays, and runs the tray icon.
// Everything here runs on the UI thread.
class App {
public:
    App();
    ~App();
    bool Start(HINSTANCE instance, bool background);
    int Run();

    // Used by the main window and the tray menu.
    HINSTANCE Instance() const { return instance_; }
    const Settings& Config() const { return settings_; }
    const std::vector<Monitor>& Monitors() const { return monitors_; }
    const std::wstring& Target() const { return target_; }  // Monitor id, or empty for all.
    void SetTarget(const std::wstring& monitorId);
    bool HasWallpaper() const;
    bool IsActive(const std::wstring& path) const;  // Chosen for the current target.
    bool UserPaused() const { return userPaused_; }
    std::wstring Status() const;
    const Player* Showing(const std::wstring& path) const;  // Null until it is ready.
    bool Playing() const;
    const std::wstring& Notice() const { return notice_; }
    bool NoticeIsGood() const { return noticeIsGood_; }
    void ClearNotice();
    void Report(const std::wstring& text, bool good = false);
    bool UpdateBusy() const { return updateBusy_; }

    void Apply(const std::wstring& path);
    void RemoveWallpaper();
    // Takes a video off the list in the window. The file itself is never touched.
    void HideVideo(const std::wstring& path);
    void ShowHidden();
    bool IsHidden(const std::wstring& path) const;
    void SetFit(Fit fit);
    void TogglePause();
    void SetPower(Power power);
    void SetPauseOnBattery(bool enabled);
    void SetShortcut(bool enabled);
    bool ShortcutTaken() const { return settings_.shortcut && !shortcutOn_; }  // By another app.
    void ChoosePauseApps(HWND owner, POINT at);
    void SetStartup(bool enabled);
    void ChooseVideo();
    void ChooseFolder();
    void OpenFolder();
    void CheckUpdates();
    void ShowWindow();
    void Exit();
    void OnMainWindowClosed();
    void RetryMissing();  // Plays a missing video again if its file is back.

private:
    // A wallpaper window on one monitor.
    struct Surface {
        HWND window = nullptr;
        Monitor monitor;
        Player* player = nullptr;  // Owned by players_.
        ComPtr<IDCompositionTarget> target;
        ComPtr<IDCompositionVisual> root, background, video;
    };

    static LRESULT CALLBACK ControllerProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK SurfaceProc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK WindowEvent(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    LRESULT OnMessage(HWND, UINT, WPARAM, LPARAM);

    void Sync();
    bool Show(const Monitor& monitor, Player* player);
    bool CreateSurface(Surface& surface);
    void LayOut(Surface& surface);
    void DestroySurface(size_t index);
    void DestroyAll();
    void FreeVideo();
    void ScheduleSync(UINT delay);
    std::wstring WantedFor(const Monitor& monitor) const;
    OptimizeJob JobFor(const std::wstring& path) const;
    Player* Newest(const std::wstring& path) const;
    void Optimize();
    void OnOptimized(Optimizer::Result result);
    void OnPlayerEvent(WPARAM id);
    void OnDeviceLost();

    void CheckCoverage();
    void UpdatePlayback();
    bool GloballyPaused() const;
    bool IsCovered(const std::wstring& monitorId) const { return covered_.contains(monitorId); }
    bool OutOfSight() const;
    bool WaitingForFile() const;
    void SetGlobalHooks(bool enabled);
    void TogglePauseApp(const std::wstring& exe);
    bool WatchesWindows() const { return settings_.pauseWhenCovered || !settings_.pauseApps.empty(); }
    void WatchThreads(const std::vector<HWND>& windows);

    void RegisterShortcut();
    void AddTrayIcon();
    void UpdateTray();
    void Balloon(const std::wstring& text);
    void TrayMenu();
    void OnUpdateResult(std::unique_ptr<UpdateResult> result);
    void Changed();
    HWND Owner() const;

    HINSTANCE instance_ = nullptr;
    HWND controller_ = nullptr;
    std::unique_ptr<MainWindow> window_;
    Settings settings_;
    Settings lastGood_;            // Restored if a newly chosen video cannot be played.
    bool trying_ = false;          // A choice has been made but not shown yet.
    std::set<std::wstring> failed_;
    std::set<std::wstring> missing_;  // Those that failed because the file was not there.
    std::wstring target_;
    std::wstring notice_;
    bool noticeIsGood_ = false;

    std::vector<Monitor> monitors_;
    DesktopHost host_;
    VideoSystem system_;
    std::vector<std::unique_ptr<Player>> players_;  // Oldest first. Destroyed before system_.
    std::unique_ptr<Optimizer> optimizer_;
    std::set<std::wstring> asIs_;  // Videos that need no smaller copy, or could not get one.
    std::vector<Surface> surfaces_;
    WPARAM nextPlayerId_ = 1;
    int attachAttempts_ = 0;
    int deviceFailures_ = 0;

    bool userPaused_ = false;
    bool locked_ = false;
    bool displayOff_ = false;
    bool asleep_ = false;
    bool onBattery_ = false;
    bool coverageTimer_ = false;
    std::set<std::wstring> covered_;  // Ids of monitors hidden behind a window.
    bool freeTimer_ = false;
    bool freed_ = false;              // Video memory was given back until the desktop can be seen again.

    std::vector<HWINEVENTHOOK> globalHooks_;
    std::vector<HWINEVENTHOOK> threadHooks_;
    std::vector<DWORD> watchedThreads_;
    std::vector<HWND> coverers_;      // Windows whose closing or moving matters.
    std::wstring pausedFor_;          // A chosen app that is open now, or empty.
    HPOWERNOTIFY displayNotify_ = nullptr;
    HPOWERNOTIFY powerNotify_ = nullptr;

    HICON trayIcon_ = nullptr;
    std::wstring trayTip_;
    bool shortcutOn_ = false;
    bool updateBusy_ = false;
    bool exiting_ = false;
};

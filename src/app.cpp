#include "app.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wtsapi32.h>

#include <algorithm>

#include "log.h"
#include "main_window.h"
#include "open_apps.h"
#include "resource.h"

namespace {

constexpr wchar_t kSurfaceClass[] = APP_ID L".Surface";
constexpr UINT kTrayId = 1;
constexpr int kPauseHotKey = 1;

constexpr UINT_PTR kSyncTimer = 1;
constexpr UINT_PTR kCoverageTimer = 2;
constexpr UINT_PTR kFreeTimer = 3;
constexpr UINT_PTR kMissingTimer = 4;
constexpr UINT kCoverageDelayMs = 200;
constexpr UINT kFreeDelayMs = 60 * 1000;
constexpr UINT kRetryDelayMs = 500;
constexpr UINT kMissingDelayMs = 1500;  // A drive that was just plugged in needs a moment.
constexpr int kMaxAttachAttempts = 60;  // Explorer can take a while to come back.
constexpr int kMaxDeviceFailures = 3;

enum Command : UINT {
    kCmdChoose = 100, kCmdWindow, kCmdPause, kCmdRemove, kCmdStartup, kCmdBattery, kCmdUpdate, kCmdExit,
    kCmdFit = 200,
    kCmdTarget = 300,  // 300 = all monitors, 301 = first monitor, ...
};

UINT g_taskbarCreated = 0;
App* g_app = nullptr;

enum class Pickable { Video, Folder, App };

// Lets the user pick a file or folder. Empty if cancelled.
std::wstring Pick(HWND owner, Pickable what, const std::wstring& start) {
    const bool folder = what == Pickable::Folder;
    ComPtr<IFileOpenDialog> dialog;
    if (!Ok(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)),
            L"FileOpenDialog")) {
        return {};
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | (folder ? FOS_PICKFOLDERS : 0));
    dialog->SetTitle(folder                   ? L"Choose your wallpaper folder"
                     : what == Pickable::App ? L"Select an app to pause for"
                                             : L"Select live wallpaper");
    if (what == Pickable::App) {
        const COMDLG_FILTERSPEC filter[] = {{L"Apps (*.exe)", L"*.exe"}};
        dialog->SetFileTypes(1, filter);
    } else if (!folder) {
        const COMDLG_FILTERSPEC filter[] = {{L"Videos (*.mp4; *.m4v)", L"*.mp4;*.m4v"}};
        dialog->SetFileTypes(1, filter);
    }
    ComPtr<IShellItem> item;
    if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        dialog->SetDefaultFolder(item.Get());
    }
    if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResult(item.ReleaseAndGetAddressOf()))) return {};
    PWSTR path = nullptr;
    std::wstring result;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) result = path;
    CoTaskMemFree(path);
    return result;
}

}  // namespace

App::App() { g_app = this; }
App::~App() { g_app = nullptr; }

bool App::Start(HINSTANCE instance, bool background) {
    instance_ = instance;
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    settings_ = Settings::Load();
    lastGood_ = settings_;
    monitors_ = ListMonitors();
    RefreshStartEntry();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = instance;
    wc.lpfnWndProc = ControllerProc;
    wc.lpszClassName = kControllerClass;
    if (!RegisterClassExW(&wc)) return false;
    wc.lpfnWndProc = SurfaceProc;
    wc.lpszClassName = kSurfaceClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) return false;

    // A hidden top-level window: message-only windows do not get broadcasts such as TaskbarCreated.
    controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, kControllerClass, L"Livescape", WS_POPUP, 0, 0, 0, 0, nullptr,
                                  nullptr, instance, nullptr);
    if (!controller_) return false;

    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power)) onBattery_ = power.ACLineStatus == 0;
    if (!WTSRegisterSessionNotification(controller_, NOTIFY_FOR_THIS_SESSION)) {
        Log(L"Lock notifications are unavailable: %lu", GetLastError());
    }
    displayNotify_ = RegisterPowerSettingNotification(controller_, &GUID_SESSION_DISPLAY_STATUS,
                                                      DEVICE_NOTIFY_WINDOW_HANDLE);
    powerNotify_ = RegisterPowerSettingNotification(controller_, &GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_WINDOW_HANDLE);

    if (FAILED(LoadIconMetric(instance, MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &trayIcon_))) {
        trayIcon_ = LoadIconW(nullptr, IDI_APPLICATION);
    }
    AddTrayIcon();
    RegisterShortcut();
    Sync();
    if (!background) ShowWindow();
    if (settings_.damaged) {
        Report(L"Your settings could not be read, so the app started fresh. The old file was kept as "
               L"settings.damaged.json.");
    }
    return true;
}

int App::Run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

// ---------------------------------------------------------------- wallpaper

std::wstring App::WantedFor(const Monitor& monitor) const {
    const std::wstring path = settings_.VideoFor(monitor.id);
    return failed_.contains(path) ? std::wstring{} : path;
}

// While a video is replaced by its smaller copy, two players have the same path.
Player* App::Newest(const std::wstring& path) const {
    for (size_t i = players_.size(); i-- > 0;) {
        if (SamePath(players_[i]->path, path)) return players_[i].get();
    }
    return nullptr;
}

const Player* App::Showing(const std::wstring& path) const {
    for (const Surface& s : surfaces_) {
        if (s.player && SamePath(s.player->path, path)) return s.player;
    }
    return nullptr;
}

OptimizeJob App::JobFor(const std::wstring& path) const {
    OptimizeJob job{path, {}, asIs_.contains(path) ? Power::Original : settings_.power};
    for (const Monitor& m : monitors_) {
        if (!SamePath(WantedFor(m), path)) continue;
        job.screen.cx = std::max(job.screen.cx, m.rect.right - m.rect.left);
        job.screen.cy = std::max(job.screen.cy, m.rect.bottom - m.rect.top);
    }
    return job;
}

// Makes smaller copies of the videos that are playing, one at a time.
void App::Optimize() {
    if (optimizer_) {
        const OptimizeJob& job = optimizer_->Job();
        const OptimizeJob now = JobFor(job.path);
        if (now.power != job.power || now.screen.cx != job.screen.cx || now.screen.cy != job.screen.cy) {
            optimizer_.reset();  // Not wanted any more.
        } else {
            optimizer_->SetPaused(!Playing());
        }
    }
    if (optimizer_ || !Playing()) return;
    for (const Surface& s : surfaces_) {
        if (!s.player || s.player->source != s.player->path) continue;
        OptimizeJob job = JobFor(s.player->path);
        // A finished copy is already being loaded.
        if (job.power == Power::Original || !job.screen.cx || !FindOptimized(job).empty()) continue;
        optimizer_ = std::make_unique<Optimizer>(controller_, std::move(job));
        return;
    }
}

void App::OnOptimized(Optimizer::Result result) {
    if (!optimizer_) return;
    if (result == Optimizer::Result::Progress) {
        if (window_) window_->Refresh();
        return;
    }
    const std::wstring path = optimizer_->Job().path;
    optimizer_.reset();
    if (result == Optimizer::Result::Done) {
        Log(L"Made a smaller copy of \"%s\"", FileName(path).c_str());
    } else {
        if (result == Optimizer::Result::Failed) Log(L"No smaller copy of \"%s\"", FileName(path).c_str());
        asIs_.insert(path);
    }
    Sync();
}

void App::ScheduleSync(UINT delay) {
    if (!exiting_) SetTimer(controller_, kSyncTimer, delay, nullptr);
}

// Makes the desktop match the settings. Nothing is put on the desktop until a video
// has been chosen and its first frame is ready.
void App::Sync() {
    if (exiting_) return;
    KillTimer(controller_, kSyncTimer);
    monitors_ = ListMonitors();
    if (!target_.empty() &&
        std::none_of(monitors_.begin(), monitors_.end(), [&](const Monitor& m) { return m.id == target_; })) {
        target_.clear();
    }

    bool wanted = false;
    for (const Monitor& m : monitors_) wanted |= !WantedFor(m).empty();
    if (!wanted) {
        DestroyAll();
        freed_ = false;
        Changed();
        return;
    }
    SetGlobalHooks(WatchesWindows());
    if (freed_) {  // Nobody can see the desktop. CheckCoverage loads the video again when they can.
        CheckCoverage();
        return;
    }
    if (!system_.Start(controller_)) {
        DestroyAll();
        if (++deviceFailures_ < kMaxDeviceFailures) {
            ScheduleSync(kRetryDelayMs * 4);
        } else {
            Report(L"The graphics card could not be used for video. See log.txt for details.");
        }
        return;
    }

    for (const Monitor& m : monitors_) {
        const std::wstring path = WantedFor(m);
        if (path.empty()) continue;
        const OptimizeJob job = JobFor(path);
        std::wstring source = FindOptimized(job);
        if (source.empty()) source = path;
        const Player* newest = Newest(path);
        if (newest && newest->source == source && newest->screen.cx == job.screen.cx &&
            newest->screen.cy == job.screen.cy) {
            continue;
        }
        players_.push_back(std::make_unique<Player>(system_, path, source, job.screen, nextPlayerId_++));
    }

    // Remove windows whose monitor is gone or no longer wants a video.
    for (size_t i = surfaces_.size(); i-- > 0;) {
        const auto it = std::find_if(monitors_.begin(), monitors_.end(),
                                     [&](const Monitor& m) { return m.id == surfaces_[i].monitor.id; });
        if (it == monitors_.end() || WantedFor(*it).empty()) DestroySurface(i);
    }

    bool attached = true;
    for (const Monitor& m : monitors_) {
        Player* player = WantedFor(m).empty() ? nullptr : Newest(WantedFor(m));
        if (player && player->state == Player::State::Ready) attached &= Show(m, player);
    }
    if (attached) {
        attachAttempts_ = 0;
    } else if (++attachAttempts_ < kMaxAttachAttempts) {
        ScheduleSync(kRetryDelayMs);
    } else {
        Log(L"Gave up looking for the desktop; will try again when Explorer restarts");
    }

    // Free videos nobody wants or still shows.
    std::erase_if(players_, [&](const std::unique_ptr<Player>& player) {
        const bool shown = std::any_of(surfaces_.begin(), surfaces_.end(),
                                       [&](const Surface& s) { return s.player == player.get(); });
        const bool needed = std::any_of(monitors_.begin(), monitors_.end(),
                                        [&](const Monitor& m) { return SamePath(WantedFor(m), player->path); });
        return !shown && !(needed && Newest(player->path) == player.get());
    });

    if (trying_ && !players_.empty() && std::all_of(players_.begin(), players_.end(), [](const auto& p) {
            return p->state == Player::State::Ready;
        })) {
        trying_ = false;
        lastGood_ = settings_;
        settings_.Save();
        std::vector<std::wstring> inUse;
        for (const auto& player : players_) inUse.push_back(player->source);
        PruneOptimized(inUse);
    }
    for (Surface& s : surfaces_) LayOut(s);
    if (system_.Running()) Ok(system_.composition->Commit(), L"Commit");

    CheckCoverage();  // Also starts or pauses playback.
}

bool App::Show(const Monitor& monitor, Player* player) {
    if (!host_ || !IsWindow(host_.parent) || !IsWindow(host_.icons)) {
        host_ = FindDesktopHost();
        if (!host_) return false;
    }
    auto it = std::find_if(surfaces_.begin(), surfaces_.end(),
                           [&](const Surface& s) { return s.monitor.id == monitor.id; });
    if (it == surfaces_.end()) {
        Surface surface;
        surface.monitor = monitor;
        if (!CreateSurface(surface)) return false;
        surfaces_.push_back(std::move(surface));
        it = surfaces_.end() - 1;
    }
    it->monitor = monitor;
    if (it->player != player) {
        it->player = player;
        Log(L"Showing \"%s\" on %s, (%ld,%ld)-(%ld,%ld)", FileName(player->path).c_str(), monitor.name.c_str(),
            monitor.rect.left, monitor.rect.top, monitor.rect.right, monitor.rect.bottom);
    }
    Ok(it->video->SetContent(player->surface.Get()), L"SetContent");
    LayOut(*it);
    Ok(system_.composition->Commit(), L"Commit");
    return PlaceWallpaper(host_, it->window, monitor.rect);
}

bool App::CreateSurface(Surface& s) {
    // Layered at full opacity: newer Windows 11 builds need it for children of Progman.
    // The window has no bitmap of its own; everything it shows comes from DirectComposition.
    s.window = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY,
                               kSurfaceClass, L"", WS_CHILD | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, 0, 0, host_.parent,
                               nullptr, instance_, nullptr);
    if (!s.window) {
        Log(L"Creating the wallpaper window failed: %lu", GetLastError());
        return false;
    }
    if (!SetLayeredWindowAttributes(s.window, 0, 255, LWA_ALPHA)) {
        Log(L"SetLayeredWindowAttributes failed: %lu", GetLastError());
    }
    IDCompositionDevice* c = system_.composition.Get();
    const bool ok = Ok(c->CreateTargetForHwnd(s.window, TRUE, &s.target), L"CreateTargetForHwnd") &&
                    Ok(c->CreateVisual(&s.root), L"CreateVisual") &&
                    Ok(c->CreateVisual(&s.background), L"CreateVisual") &&
                    Ok(c->CreateVisual(&s.video), L"CreateVisual") &&
                    Ok(s.background->SetContent(system_.black.Get()), L"SetContent") &&
                    Ok(s.root->AddVisual(s.background.Get(), FALSE, nullptr), L"AddVisual") &&
                    Ok(s.root->AddVisual(s.video.Get(), TRUE, s.background.Get()), L"AddVisual") &&
                    Ok(s.video->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR),
                       L"SetBitmapInterpolationMode") &&
                    Ok(s.target->SetRoot(s.root.Get()), L"SetRoot");
    if (!ok) {
        DestroyWindow(s.window);
        s = {};
    }
    return ok;
}

// Scales and centres the video for the chosen fit mode.
void App::LayOut(Surface& s) {
    if (!s.player || !s.player->output.cx) return;
    const float mw = static_cast<float>(s.monitor.rect.right - s.monitor.rect.left);
    const float mh = static_cast<float>(s.monitor.rect.bottom - s.monitor.rect.top);
    float sx = mw / s.player->output.cx, sy = mh / s.player->output.cy;
    if (settings_.fit == Fit::Fill) sx = sy = std::max(sx, sy);
    if (settings_.fit == Fit::Fit) sx = sy = std::min(sx, sy);
    const D2D_MATRIX_3X2_F video{{{sx, 0, 0, sy, (mw - s.player->output.cx * sx) / 2,
                                   (mh - s.player->output.cy * sy) / 2}}};
    const D2D_MATRIX_3X2_F background{{{mw, 0, 0, mh, 0, 0}}};
    Ok(s.video->SetTransform(video), L"SetTransform");
    Ok(s.background->SetTransform(background), L"SetTransform");
}

void App::DestroySurface(size_t index) {
    // Taken out of the list first so WM_NCDESTROY is not mistaken for a lost desktop.
    Surface surface = std::move(surfaces_[index]);
    surfaces_.erase(surfaces_.begin() + static_cast<ptrdiff_t>(index));
    if (surface.window && IsWindow(surface.window)) DestroyWindow(surface.window);
}

void App::DestroyAll() {
    FreeVideo();
    SetGlobalHooks(false);
}

void App::FreeVideo() {
    const bool hadSurfaces = !surfaces_.empty();
    while (!surfaces_.empty()) DestroySurface(surfaces_.size() - 1);
    optimizer_.reset();
    players_.clear();
    system_.Stop();
    if (hadSurfaces) RestoreDesktop(host_);
    host_ = {};
}

void App::OnPlayerEvent(WPARAM id) {
    const auto it = std::find_if(players_.begin(), players_.end(), [&](const auto& p) { return p->id == id; });
    if (it == players_.end()) return;
    Player& player = **it;
    if (!player.OnEvent()) return;
    if (player.state == Player::State::Failed && system_.device && FAILED(system_.device->GetDeviceRemovedReason())) {
        OnDeviceLost();
        return;
    }
    if (player.state != Player::State::Failed) {
        deviceFailures_ = 0;
        Sync();
        return;
    }

    const std::wstring path = player.path;
    const std::wstring message = L"Cannot play \"" + FileName(path) + L"\". " + player.error;
    for (size_t i = surfaces_.size(); i-- > 0;) {
        if (surfaces_[i].player == &player) DestroySurface(i);
    }
    const bool copy = player.source != path;
    if (copy) DeleteFileW(player.source.c_str());
    players_.erase(it);
    if (copy) {  // Only the smaller copy is broken. Play the original instead.
        Log(L"%s", message.c_str());
        asIs_.insert(path);
        Sync();
        return;
    }
    failed_.insert(path);
    if (!FileExists(path)) missing_.insert(path);
    if (trying_) {  // Go back to what was showing before.
        trying_ = false;
        settings_.video = lastGood_.video;
        settings_.perMonitor = lastGood_.perMonitor;
    }
    Sync();
    Report(WaitingForFile() ? message + L" It starts again when the file is back." : message);
}

bool App::WaitingForFile() const {
    return std::any_of(monitors_.begin(), monitors_.end(),
                       [&](const Monitor& m) { return missing_.contains(settings_.VideoFor(m.id)); });
}

// Only called when something happened that could have brought the file back.
void App::RetryMissing() {
    const size_t back = std::erase_if(missing_, [&](const std::wstring& path) {
        return FileExists(path) && failed_.erase(path);
    });
    if (!back || exiting_) return;
    Log(L"A missing video is back");
    notice_.clear();
    Sync();
}

void App::OnDeviceLost() {
    if (!system_.Running()) return;
    Log(L"Graphics device lost (0x%08lX); rebuilding",
        system_.device ? static_cast<unsigned long>(system_.device->GetDeviceRemovedReason()) : 0ul);
    DestroyAll();
    if (++deviceFailures_ <= kMaxDeviceFailures) {
        ScheduleSync(kRetryDelayMs * 2);
    } else {
        Report(L"The graphics driver keeps failing, so the wallpaper was stopped. Choose it again to retry.");
    }
}

// ---------------------------------------------------------------- pausing

bool App::GloballyPaused() const {
    return userPaused_ || locked_ || displayOff_ || asleep_ || !pausedFor_.empty() ||
           (onBattery_ && settings_.pauseOnBattery);
}

// True when no wallpaper could be seen on any monitor. A pause the user can look at
// does not count, because the still picture has to stay.
bool App::OutOfSight() const {
    if (locked_ || displayOff_ || asleep_) return true;
    return std::all_of(monitors_.begin(), monitors_.end(),
                       [&](const Monitor& m) { return WantedFor(m).empty() || IsCovered(m.id); });
}

void App::UpdatePlayback() {
    const bool hidden = OutOfSight();
    if (freed_ && !hidden) {
        freed_ = false;
        Log(L"Desktop visible again; loading the video");
        ScheduleSync(USER_TIMER_MINIMUM);
    }
    const bool wait = hidden && !players_.empty();
    if (wait && !freeTimer_) {
        freeTimer_ = SetTimer(controller_, kFreeTimer, kFreeDelayMs, nullptr) != 0;
    } else if (!wait && freeTimer_) {
        KillTimer(controller_, kFreeTimer);
        freeTimer_ = false;
    }
    for (const auto& player : players_) {
        const bool visible = std::any_of(surfaces_.begin(), surfaces_.end(), [&](const Surface& s) {
            return s.player == player.get() && !IsCovered(s.monitor.id);
        });
        player->SetPlaying(visible && !GloballyPaused());
    }
    Optimize();
    Changed();
}

void App::CheckCoverage() {
    std::vector<HWND> covering;
    if (settings_.pauseWhenCovered && HasWallpaper()) covering = FindCoveringWindows(monitors_);
    coverers_.clear();
    covered_.clear();
    for (size_t i = 0; i < covering.size(); ++i) {
        if (!covering[i]) continue;
        covered_.insert(monitors_[i].id);
        coverers_.push_back(covering[i]);
    }
    pausedFor_.clear();
    if (HasWallpaper()) {
        const std::vector<HWND> open = FindAppWindows(settings_.pauseApps);
        if (!open.empty()) pausedFor_ = AppOf(open.front());
        coverers_.insert(coverers_.end(), open.begin(), open.end());
    }
    std::vector<HWND> watch = coverers_;
    if (WatchesWindows() && HasWallpaper()) watch.push_back(GetForegroundWindow());
    WatchThreads(watch);
    UpdatePlayback();
}

void App::SetGlobalHooks(bool enabled) {
    if (enabled == !globalHooks_.empty()) return;
    if (enabled) {
        // These are rare, so listening to every process costs nothing noticeable.
        constexpr DWORD ranges[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
                                       {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
                                       {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
        for (const auto& range : ranges) {
            if (HWINEVENTHOOK hook = SetWinEventHook(range[0], range[1], nullptr, WindowEvent, 0, 0,
                                                     WINEVENT_OUTOFCONTEXT)) {
                globalHooks_.push_back(hook);
            }
        }
    } else {
        for (HWINEVENTHOOK hook : globalHooks_) UnhookWinEvent(hook);
        globalHooks_.clear();
        WatchThreads({});
    }
}

// Move and resize events are frequent, so only follow the foreground window and the
// windows that currently cover a monitor.
void App::WatchThreads(const std::vector<HWND>& windows) {
    std::vector<DWORD> threads;
    for (HWND window : windows) {
        const DWORD thread = window ? GetWindowThreadProcessId(window, nullptr) : 0;
        if (thread) threads.push_back(thread);
    }
    std::sort(threads.begin(), threads.end());
    threads.erase(std::unique(threads.begin(), threads.end()), threads.end());
    if (threads == watchedThreads_) return;
    for (HWINEVENTHOOK hook : threadHooks_) UnhookWinEvent(hook);
    threadHooks_.clear();
    watchedThreads_ = threads;
    for (const DWORD thread : threads) {
        for (const auto& [first, last] : {std::pair<DWORD, DWORD>{EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE},
                                          {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE}}) {
            if (HWINEVENTHOOK hook =
                    SetWinEventHook(first, last, nullptr, WindowEvent, 0, thread, WINEVENT_OUTOFCONTEXT)) {
                threadHooks_.push_back(hook);
            }
        }
    }
}

void CALLBACK App::WindowEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!g_app || !window || object != OBJID_WINDOW || child != CHILDID_SELF || g_app->coverageTimer_) return;
    const bool known = std::find(g_app->coverers_.begin(), g_app->coverers_.end(), window) != g_app->coverers_.end();
    if ((event == EVENT_OBJECT_DESTROY || event == EVENT_OBJECT_HIDE) && !known) return;
    if ((event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_LOCATIONCHANGE) &&
        (GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)) {
        return;
    }
    // Collects a burst of events into one check.
    g_app->coverageTimer_ = SetTimer(g_app->controller_, kCoverageTimer, kCoverageDelayMs, nullptr) != 0;
}

// ---------------------------------------------------------------- commands

bool App::HasWallpaper() const {
    return std::any_of(monitors_.begin(), monitors_.end(), [&](const Monitor& m) { return !WantedFor(m).empty(); });
}

bool App::IsActive(const std::wstring& path) const {
    return std::any_of(monitors_.begin(), monitors_.end(), [&](const Monitor& m) {
        return (target_.empty() || m.id == target_) && SamePath(WantedFor(m), path);
    });
}

bool App::Playing() const {
    return !players_.empty() && !surfaces_.empty() && !GloballyPaused() && !OutOfSight();
}

std::wstring App::Status() const {
    if (!HasWallpaper() && WaitingForFile()) return L"Waiting for the video file to come back";
    if (!HasWallpaper()) return L"No live wallpaper is set. Your Windows wallpaper is showing.";
    if (surfaces_.empty() && !freed_) return L"Loading\u2026";
    if (userPaused_) return L"Paused";
    if (locked_ || displayOff_ || asleep_) return L"Paused while you are away";
    if (onBattery_ && settings_.pauseOnBattery) return L"Paused to save battery";
    if (!pausedFor_.empty()) return L"Paused while " + AppTitle(pausedFor_) + L" is open";
    if (OutOfSight()) return L"Paused while covered";
    if (players_.empty()) return L"Loading\u2026";
    if (optimizer_) return L"Optimizing " + std::to_wstring(optimizer_->Percent()) + L"%";
    return L"Playing";
}

void App::SetTarget(const std::wstring& monitorId) {
    target_ = monitorId;
    Changed();
}

void App::Apply(const std::wstring& path) {
    notice_.clear();
    freed_ = false;
    failed_.clear();
    missing_.clear();
    asIs_.clear();
    deviceFailures_ = attachAttempts_ = 0;
    if (!trying_) lastGood_ = settings_;
    trying_ = true;
    if (target_.empty()) {
        settings_.video = path;
        settings_.perMonitor.clear();
    } else {
        settings_.perMonitor[target_] = path;
    }
    std::erase_if(settings_.hidden, [&](const std::wstring& h) { return SamePath(h, path); });
    userPaused_ = false;
    Sync();
}

void App::RemoveWallpaper() {
    trying_ = false;
    if (target_.empty()) {
        settings_.video.clear();
        settings_.perMonitor.clear();
    } else {
        settings_.perMonitor[target_].clear();
    }
    lastGood_ = settings_;
    settings_.Save();
    Sync();
}

bool App::IsHidden(const std::wstring& path) const {
    return std::any_of(settings_.hidden.begin(), settings_.hidden.end(),
                       [&](const std::wstring& h) { return SamePath(h, path); });
}

void App::HideVideo(const std::wstring& path) {
    if (!IsHidden(path)) settings_.hidden.push_back(path);
    lastGood_.hidden = settings_.hidden;
    settings_.Save();
    Report(L"Removed from the list. The file was not deleted. You can bring it back in Settings.", true);
}

void App::ShowHidden() {
    settings_.hidden.clear();
    lastGood_.hidden.clear();
    settings_.Save();
    Changed();
}

void App::SetFit(Fit fit) {
    settings_.fit = lastGood_.fit = fit;
    settings_.Save();
    for (Surface& s : surfaces_) LayOut(s);
    if (system_.Running()) Ok(system_.composition->Commit(), L"Commit");
    Changed();
}

void App::TogglePause() {
    userPaused_ = !userPaused_;
    UpdatePlayback();
}

void App::SetPower(Power power) {
    settings_.power = lastGood_.power = power;
    settings_.Save();
    asIs_.clear();
    Sync();
}

void App::SetPauseOnBattery(bool enabled) {
    settings_.pauseOnBattery = lastGood_.pauseOnBattery = enabled;
    settings_.Save();
    UpdatePlayback();
}

// Windows watches for the keys, so this costs nothing while they are not pressed.
void App::RegisterShortcut() {
    if (shortcutOn_) UnregisterHotKey(controller_, kPauseHotKey);
    shortcutOn_ = settings_.shortcut &&
                  RegisterHotKey(controller_, kPauseHotKey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'P');
    if (ShortcutTaken()) Log(L"Ctrl + Alt + P is not available: %lu", GetLastError());
}

void App::SetShortcut(bool enabled) {
    settings_.shortcut = lastGood_.shortcut = enabled;
    settings_.Save();
    RegisterShortcut();
    if (ShortcutTaken()) Report(L"Another app already uses Ctrl + Alt + P. Close it, then turn this off and on again.");
    Changed();
}

// A menu of the apps that are open now and the ones already chosen, which have a check mark.
void App::ChoosePauseApps(HWND owner, POINT at) {
    std::vector<OpenApp> apps = ListOpenApps();
    const auto chosen = [&](const std::wstring& exe) {
        return std::any_of(settings_.pauseApps.begin(), settings_.pauseApps.end(),
                           [&](const std::wstring& e) { return SamePath(e, exe); });
    };
    for (const std::wstring& exe : settings_.pauseApps) {
        if (std::none_of(apps.begin(), apps.end(), [&](const OpenApp& a) { return SamePath(a.exe, exe); })) {
            apps.push_back({exe, AppTitle(exe)});
        }
    }
    constexpr UINT kFirst = 1, kBrowse = 5000;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"Pause the wallpaper while these are open");
    for (size_t i = 0; i < apps.size() && i < 100; ++i) {
        std::wstring label = apps[i].name;
        for (size_t p = 0; (p = label.find(L'&', p)) != std::wstring::npos; p += 2) label.insert(p, 1, L'&');
        AppendMenuW(menu, MF_STRING | (chosen(apps[i].exe) ? MF_CHECKED : 0u), kFirst + i, label.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kBrowse, L"Find another app\u2026");
    const UINT command = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN, at.x, at.y, owner, nullptr));
    DestroyMenu(menu);
    if (command == kBrowse) {
        const std::wstring exe = FileName(Pick(owner, Pickable::App, L""));
        if (exe.empty()) return;
        if (!CanPauseFor(exe)) return Report(AppTitle(exe) + L" is always open, so the wallpaper would never play.");
        if (!chosen(exe)) TogglePauseApp(exe);
    } else if (command >= kFirst && command - kFirst < apps.size()) {
        TogglePauseApp(apps[command - kFirst].exe);
    }
}

void App::TogglePauseApp(const std::wstring& exe) {
    if (!std::erase_if(settings_.pauseApps, [&](const std::wstring& e) { return SamePath(e, exe); })) {
        settings_.pauseApps.push_back(exe);
    }
    lastGood_.pauseApps = settings_.pauseApps;
    settings_.Save();
    SetGlobalHooks(WatchesWindows() && HasWallpaper());
    CheckCoverage();
}

void App::SetStartup(bool enabled) {
    if (!SetStartWithWindows(enabled)) Report(L"Windows did not allow the startup setting to be changed.");
    Changed();
}

HWND App::Owner() const { return window_ ? window_->Handle() : nullptr; }

void App::ChooseVideo() {
    const std::wstring path = Pick(Owner(), Pickable::Video, settings_.folder);
    if (!path.empty()) Apply(path);
}

void App::ChooseFolder() {
    const std::wstring path = Pick(Owner(), Pickable::Folder, settings_.folder);
    if (path.empty()) return;
    settings_.folder = lastGood_.folder = path;
    settings_.Save();
    if (window_) window_->ReloadFolder();
}

void App::OpenFolder() {
    ShellExecuteW(Owner(), L"open", settings_.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void App::Exit() { DestroyWindow(controller_); }

void App::ShowWindow() {
    if (!window_) {
        window_ = std::make_unique<MainWindow>(*this);
        if (!window_->Create()) {
            window_.reset();
            return;
        }
    }
    window_->Activate();
}

void App::OnMainWindowClosed() {
    window_.reset();
    if (exiting_) return;
    if (!HasWallpaper() && !WaitingForFile()) {  // Nothing to keep running for.
        Exit();
        return;
    }
    if (!settings_.trayHintShown) {
        settings_.trayHintShown = lastGood_.trayHintShown = true;
        settings_.Save();
        Balloon(L"Your wallpaper keeps playing. Right-click this icon to change it or exit.");
    }
}

void App::Report(const std::wstring& text, bool good) {
    Log(L"%s", text.c_str());
    notice_ = text;
    noticeIsGood_ = good;
    if (window_) {
        window_->Announce(text);
    } else {
        Balloon(text);
    }
    Changed();
}

void App::ClearNotice() {
    notice_.clear();
    Changed();
}

void App::Changed() {
    UpdateTray();
    if (window_) window_->Refresh();
}

// ---------------------------------------------------------------- updates

void App::CheckUpdates() {
    if (updateBusy_) return;
    updateBusy_ = true;
    notice_.clear();
    CheckForUpdate(controller_);
    Changed();
}

void App::OnUpdateResult(std::unique_ptr<UpdateResult> result) {
    updateBusy_ = false;
    switch (result->kind) {
        case UpdateResult::Kind::UpToDate:
            Report(L"You have the newest version, " APP_VERSION L".", true);
            break;
        case UpdateResult::Kind::Failed:
            Report(result->message);
            break;
        case UpdateResult::Kind::Available: {
            const std::wstring text = L"Version " + result->version + L" is available. You have " APP_VERSION L".";
            const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Update and restart"}};
            TASKDIALOGCONFIG config{sizeof(config)};
            config.hwndParent = Owner();
            config.pszWindowTitle = L"Livescape";
            config.pszMainInstruction = L"Update Livescape?";
            config.pszContent = text.c_str();
            config.cButtons = 1;
            config.pButtons = buttons;
            config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
            int choice = 0;
            if (Ok(TaskDialogIndirect(&config, &choice, nullptr, nullptr), L"TaskDialog") && choice == IDOK) {
                updateBusy_ = true;
                InstallUpdate(controller_, *result);
            }
            Changed();
            break;
        }
        case UpdateResult::Kind::Installed:
            if (StartUpdatedApp()) {
                Exit();
            } else {
                Report(L"The update is installed. Close and reopen Livescape to use it.");
            }
            break;
    }
}

// ---------------------------------------------------------------- tray

void App::AddTrayIcon() {
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = controller_;
    data.uID = kTrayId;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = WM_APP_TRAY;
    data.hIcon = trayIcon_;
    wcscpy_s(data.szTip, L"Livescape");
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        Log(L"Adding the tray icon failed");
        return;
    }
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
    trayTip_.clear();
}

void App::UpdateTray() {
    const std::wstring tip = L"Livescape\n" + Status();
    if (exiting_ || tip == trayTip_) return;
    trayTip_ = tip;
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = controller_;
    data.uID = kTrayId;
    data.uFlags = NIF_TIP | NIF_SHOWTIP;
    wcsncpy_s(data.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void App::Balloon(const std::wstring& text) {
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = controller_;
    data.uID = kTrayId;
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_NONE;
    wcscpy_s(data.szInfoTitle, L"Livescape");
    wcsncpy_s(data.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void App::TrayMenu() {
    const auto check = [](bool on) { return static_cast<UINT>(MF_STRING | (on ? MF_CHECKED : MF_UNCHECKED)); };
    const bool active = HasWallpaper();
    HMENU menu = CreatePopupMenu(), fit = CreatePopupMenu(), show = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCmdWindow, L"My wallpapers");
    AppendMenuW(menu, MF_STRING, kCmdChoose, L"Select wallpaper\u2026");
    AppendMenuW(show, check(target_.empty()), kCmdTarget, L"All monitors");
    for (size_t i = 0; i < monitors_.size(); ++i) {
        AppendMenuW(show, check(target_ == monitors_[i].id), kCmdTarget + 1 + i, monitors_[i].name.c_str());
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(show), L"Choose monitor");
    const wchar_t* fits[] = {L"Fill", L"Fit", L"Stretch"};
    for (UINT i = 0; i < 3; ++i) AppendMenuW(fit, check(static_cast<UINT>(settings_.fit) == i), kCmdFit + i, fits[i]);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(fit), L"Fit mode");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (active ? 0 : MF_GRAYED), kCmdPause, ((userPaused_ ? L"Resume" : L"Pause") + std::wstring(shortcutOn_ ? L"\tCtrl+Alt+P" : L"")).c_str());
    AppendMenuW(menu, MF_STRING | (active ? 0 : MF_GRAYED), kCmdRemove, L"Remove live wallpaper");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, check(StartsWithWindows()), kCmdStartup, L"Start with Windows");
    if (HasBattery()) AppendMenuW(menu, check(settings_.pauseOnBattery), kCmdBattery, L"Pause on battery");
    AppendMenuW(menu, MF_STRING | (updateBusy_ ? MF_GRAYED : 0), kCmdUpdate, L"Check for updates");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, L"Exit");
    SetMenuDefaultItem(menu, kCmdWindow, FALSE);

    POINT at;
    GetCursorPos(&at);
    SetForegroundWindow(controller_);  // Otherwise the menu does not close on an outside click.
    const UINT command = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, controller_, nullptr));
    DestroyMenu(menu);  // Destroys the submenus too.

    switch (command) {
        case 0: return;
        case kCmdWindow: return ShowWindow();
        case kCmdChoose: return ChooseVideo();
        case kCmdPause: return TogglePause();
        case kCmdRemove: return RemoveWallpaper();
        case kCmdStartup: return SetStartup(!StartsWithWindows());
        case kCmdBattery: return SetPauseOnBattery(!settings_.pauseOnBattery);
        case kCmdUpdate: return CheckUpdates();
        case kCmdExit: return Exit();
    }
    if (command >= kCmdFit && command < kCmdFit + 3) {
        SetFit(static_cast<Fit>(command - kCmdFit));
    } else if (command == kCmdTarget) {
        SetTarget(L"");
    } else if (command > kCmdTarget && command - kCmdTarget <= monitors_.size()) {
        SetTarget(monitors_[command - kCmdTarget - 1].id);
    }
}

// ---------------------------------------------------------------- messages

LRESULT App::OnMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == g_taskbarCreated && g_taskbarCreated != 0) {
        Log(L"Explorer restarted");
        AddTrayIcon();
        UpdateTray();
        host_ = {};
        attachAttempts_ = 0;
        ScheduleSync(kRetryDelayMs);
        return 0;
    }
    switch (message) {
        case WM_TIMER:
            if (wParam == kSyncTimer) {
                Sync();
            } else if (wParam == kCoverageTimer) {
                KillTimer(window, kCoverageTimer);
                coverageTimer_ = false;
                CheckCoverage();
            } else if (wParam == kMissingTimer) {
                KillTimer(window, kMissingTimer);
                RetryMissing();
            } else if (wParam == kFreeTimer) {
                KillTimer(window, kFreeTimer);
                freeTimer_ = false;
                if (OutOfSight() && !trying_ && !players_.empty()) {
                    Log(L"Desktop out of sight; freeing the video's memory");
                    freed_ = true;
                    FreeVideo();
                    Changed();
                }
            }
            return 0;
        case WM_HOTKEY:
            if (wParam == kPauseHotKey && HasWallpaper()) TogglePause();
            return 0;
        case WM_APP_PLAYER:
            OnPlayerEvent(wParam);
            return 0;
        case WM_APP_OPTIMIZED:
            OnOptimized(static_cast<Optimizer::Result>(wParam));
            return 0;
        case WM_APP_DEVICE_LOST:
            OnDeviceLost();
            return 0;
        case WM_APP_SHOW:
            ShowWindow();
            return 0;
        case WM_APP_UPDATE:
            OnUpdateResult(std::unique_ptr<UpdateResult>(reinterpret_cast<UpdateResult*>(lParam)));
            return 0;
        case WM_APP_TRAY:
            if (LOWORD(lParam) == NIN_SELECT || LOWORD(lParam) == NIN_KEYSELECT) ShowWindow();
            if (LOWORD(lParam) == WM_CONTEXTMENU) TrayMenu();
            return 0;
        case WM_DISPLAYCHANGE:
            attachAttempts_ = 0;
            ScheduleSync(kRetryDelayMs);  // Windows sends several while it rearranges monitors.
            return 0;
        case WM_DEVICECHANGE:   // A drive was plugged in,
        case WM_SETTINGCHANGE:  // or given a letter.
            if (!missing_.empty()) SetTimer(window, kMissingTimer, kMissingDelayMs, nullptr);
            break;
        case WM_WTSSESSION_CHANGE:
            if (wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_UNLOCK) {
                locked_ = wParam == WTS_SESSION_LOCK;
                if (!locked_ && !missing_.empty()) SetTimer(window, kMissingTimer, kMissingDelayMs, nullptr);
                UpdatePlayback();
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND) {
                asleep_ = true;
            } else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
                asleep_ = false;
            } else if (wParam == PBT_POWERSETTINGCHANGE) {
                const auto& setting = *reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
                const DWORD value = *reinterpret_cast<const DWORD*>(setting.Data);
                if (setting.PowerSetting == GUID_SESSION_DISPLAY_STATUS) displayOff_ = value == 0;
                if (setting.PowerSetting == GUID_ACDC_POWER_SOURCE) onBattery_ = value != PoAc;
            }
            UpdatePlayback();
            return TRUE;
        case WM_ENDSESSION:
            if (wParam) DestroyWindow(window);
            return 0;
        case WM_DESTROY: {
            exiting_ = true;
            if (window_) DestroyWindow(window_->Handle());
            DestroyAll();
            if (shortcutOn_) UnregisterHotKey(window, kPauseHotKey);
            if (displayNotify_) UnregisterPowerSettingNotification(displayNotify_);
            if (powerNotify_) UnregisterPowerSettingNotification(powerNotify_);
            WTSUnRegisterSessionNotification(window);
            NOTIFYICONDATAW data{sizeof(data)};
            data.hWnd = window;
            data.uID = kTrayId;
            Shell_NotifyIconW(NIM_DELETE, &data);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK App::ControllerProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    return g_app ? g_app->OnMessage(window, message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK App::SurfaceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) {
        ValidateRect(window, nullptr);
        return 0;
    }
    if (message == WM_NCDESTROY && g_app) {
        for (size_t i = 0; i < g_app->surfaces_.size(); ++i) {
            if (g_app->surfaces_[i].window != window) continue;
            // Explorer took the parent window down with it.
            Log(L"The desktop window was destroyed; reattaching");
            g_app->surfaces_[i].window = nullptr;
            g_app->DestroySurface(i);
            g_app->host_ = {};
            g_app->attachAttempts_ = 0;
            g_app->ScheduleSync(kRetryDelayMs);
            break;
        }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

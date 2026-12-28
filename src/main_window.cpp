#include "main_window.h"

#include <commctrl.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <ole2.h>
#include <psapi.h>
#include <uiautomation.h>
#include <wincodec.h>
#include <windowsx.h>

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <thread>

#include "app.h"
#include "log.h"
#include "open_apps.h"
#include "resource.h"

namespace {

constexpr wchar_t kClass[] = APP_ID L".Window";
constexpr UINT kThumbnailReady = WM_APP + 20;
constexpr UINT kScanDone = WM_APP + 21;    // wParam: scan number, lParam: std::vector<std::wstring>*
constexpr UINT kInvokeItem = WM_APP + 22;  // wParam: AccessibleItem id
constexpr size_t kMaxFiles = 500;
constexpr size_t kMaxFolders = 1000;
constexpr int kMaxDepth = 6;

// Sizes in device-independent pixels.
constexpr float kSidebar = 196;
constexpr float kSidebarNarrow = 64;  // Only icons.
constexpr float kNarrow = 820;        // Windows below this width use it.
constexpr float kColumn = 1320;       // Widest the page gets. Beyond this it is centred.
constexpr float kSettingsColumn = 1000;
constexpr float kWide = 1560;         // From this width on, the wallpapers are in a panel beside the preview.
constexpr float kWideHeight = 760;
constexpr float kWideColumn = 2000;
constexpr float kRoomyWidth = 1880;   // From this size on, everything is drawn larger instead.
constexpr float kRoomyHeight = 1000;
constexpr float kButton = 36;
constexpr float kGap = 8;
constexpr float kHeroMin = 270;
constexpr float kHeroMax = 520;    // With several rows of cards below it.
constexpr float kCorner = 30;
constexpr float kCardGap = 16;
constexpr float kCardMin = 220;
constexpr float kCardMax = 520;
constexpr float kSettingsTop = 70;
constexpr UINT_PTR kAnimate = 1;
constexpr UINT_PTR kUsage = 2;
constexpr UINT_PTR kRetry = 3;
constexpr UINT kFrameMs = 16;  // About 60 frames per second while something moves.
constexpr float kPill = kButton / 2;  // Fully rounded buttons.
constexpr float kRow = 68;
constexpr float kNotice = 44;
constexpr int kMinWidth = 560;
constexpr int kMinHeight = 440;

constexpr wchar_t kIconPictures[] = L"\uE8B9";
constexpr wchar_t kIconSettings[] = L"\uE713";
constexpr wchar_t kIconExit[] = L"\uE7E8";
constexpr wchar_t kIconPlay[] = L"\uE768";
constexpr wchar_t kIconPause[] = L"\uE769";
constexpr wchar_t kIconRemove[] = L"\uE74D";
constexpr wchar_t kIconClose[] = L"\uE711";
constexpr wchar_t kIconAdd[] = L"\uE710";
constexpr wchar_t kIconFolder[] = L"\uE838";
constexpr wchar_t kIconUpdate[] = L"\uE895";
constexpr wchar_t kIconPower[] = L"\uE7E8";
constexpr wchar_t kIconBattery[] = L"\uE945";
constexpr wchar_t kIconApps[] = L"\uE71D";
constexpr wchar_t kIconKeyboard[] = L"\uE765";
constexpr wchar_t kIconSpeed[] = L"\uEC4A";
constexpr wchar_t kIconUsage[] = L"\uE9D9";

D2D1_COLOR_F Rgb(UINT32 rgb) { return D2D1::ColorF(rgb); }

bool SystemUsesLightTheme() {
    DWORD value = 1, size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value != 0;
}

bool IsVideo(const wchar_t* name) {
    const wchar_t* dot = wcsrchr(name, L'.');
    return dot && (_wcsicmp(dot, L".mp4") == 0 || _wcsicmp(dot, L".m4v") == 0);
}

// Videos in the folder and its subfolders. Links to other places are not followed.
std::vector<std::wstring> ListVideos(const std::wstring& root) {
    std::vector<std::wstring> files;
    std::vector<std::pair<std::wstring, int>> folders;
    if (!root.empty()) folders.push_back({root.ends_with(L'\\') ? root : root + L"\\", 0});
    for (size_t i = 0; i < folders.size() && files.size() < kMaxFiles; ++i) {
        const auto [base, depth] = folders[i];
        WIN32_FIND_DATAW found{};
        HANDLE search = FindFirstFileExW(LongPath(base + L"*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch,
                                         nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (search == INVALID_HANDLE_VALUE) continue;
        do {
            const DWORD a = found.dwFileAttributes;
            const bool link = (a & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(found.dwReserved0);
            if ((a & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) || link) continue;
            if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
                if (IsVideo(found.cFileName)) files.push_back(base + found.cFileName);
            } else if (found.cFileName[0] != L'.' && depth < kMaxDepth && folders.size() < kMaxFolders) {
                folders.push_back({base + found.cFileName + L"\\", depth + 1});
            }
        } while (files.size() < kMaxFiles && FindNextFileW(search, &found));
        FindClose(search);
    }
    std::sort(files.begin(), files.end(), [](const std::wstring& a, const std::wstring& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(), -1,
                               b.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    return files;
}

// "rainy-city_night.mp4" -> "Rainy city night"
std::wstring Title(const std::wstring& path) {
    std::wstring name = FileName(path);
    name.resize(std::min(name.size(), name.find_last_of(L'.')));
    if (name.find(L' ') == std::wstring::npos) {
        std::replace_if(name.begin(), name.end(), [](wchar_t c) { return c == L'-' || c == L'_'; }, L' ');
    }
    if (!name.empty()) CharUpperBuffW(name.data(), 1);
    return name;
}

D2D1_COLOR_F Fade(D2D1_COLOR_F color, float opacity) {
    color.a *= opacity;
    return color;
}

float Mix(float a, float b, float t) { return a + (b - a) * t; }

D2D1_COLOR_F Mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
    return {Mix(a.r, b.r, t), Mix(a.g, b.g, t), Mix(a.b, b.b, t), Mix(a.a, b.a, t)};
}

float Ease(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }

D2D1_RECT_F Grow(const D2D1_RECT_F& r, float by) { return {r.left - by, r.top - by, r.right + by, r.bottom + by}; }

bool Contains(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

}  // namespace

MainWindow::~MainWindow() {
    // Without a last commit the compositor would keep the picture and the graphics device.
    if (visual_) visual_->SetContent(nullptr);
    surface_.Reset();
    visual_.Reset();
    root_.Reset();
    if (composition_) Ok(composition_->Commit(), L"Final commit for the window");
}

bool MainWindow::Create() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = app_.Instance();
    wc.lpfnWndProc = Proc;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP));
    RegisterClassExW(&wc);  // Fails harmlessly the second time the window is opened.

    if (!Ok(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()), L"D2D1CreateFactory") ||
        !Ok(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &dwrite_),
            L"DWriteCreateFactory")) {
        return false;
    }
    const auto format = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out,
                            const wchar_t* font) {
        if (!Ok(dwrite_->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, size, L"", &out),
                L"CreateTextFormat")) {
            return false;
        }
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ComPtr<IDWriteInlineObject> ellipsis;
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(out.Get(), &ellipsis))) {
            out->SetTrimming(&trimming, ellipsis.Get());
        }
        return true;
    };
    // Windows 11 has Segoe Fluent Icons; Windows 10 has the same symbols in MDL2 Assets.
    ComPtr<IDWriteFontCollection> fonts;
    UINT32 fontIndex = 0;
    BOOL fluent = FALSE, variable = FALSE;
    if (SUCCEEDED(dwrite_->GetSystemFontCollection(&fonts))) {
        fonts->FindFamilyName(L"Segoe Fluent Icons", &fontIndex, &fluent);
        fonts->FindFamilyName(L"Segoe UI Variable Display", &fontIndex, &variable);
    }
    const wchar_t* large = variable ? L"Segoe UI Variable Display" : L"Segoe UI";
    const wchar_t* text = variable ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* icons = fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    if (!format(30, DWRITE_FONT_WEIGHT_BOLD, display_, large) || !format(24, DWRITE_FONT_WEIGHT_SEMI_BOLD, title_, large) || !format(16, DWRITE_FONT_WEIGHT_SEMI_BOLD, heading_, large) ||
        !format(14, DWRITE_FONT_WEIGHT_NORMAL, body_, text) || !format(12, DWRITE_FONT_WEIGHT_NORMAL, small_, text) ||
        !format(16, DWRITE_FONT_WEIGHT_NORMAL, icon_, icons) || !format(26, DWRITE_FONT_WEIGHT_NORMAL, bigIcon_, icons)) {
        return false;
    }

    // Centred on the monitor the pointer is on, at that monitor's scale.
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    const RECT& work = mi.rcWork;
    if (!CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, kClass, L"Livescape", WS_OVERLAPPEDWINDOW, work.left, work.top, 100, 100, nullptr,
                         nullptr, app_.Instance(), this)) {
        Log(L"Creating the main window failed: %lu", GetLastError());
        return false;
    }
    const int dpi = static_cast<int>(GetDpiForWindow(window_));
    const int width = std::min(MulDiv(1160, dpi, 96), static_cast<int>(work.right - work.left));
    const int height = std::min(MulDiv(820, dpi, 96), static_cast<int>(work.bottom - work.top));
    SetWindowPos(window_, nullptr, (work.left + work.right - width) / 2, (work.top + work.bottom - height) / 2, width,
                 height, SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyTheme();
    DragAcceptFiles(window_, TRUE);
    BOOL motion = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &motion, 0);
    motion_ = motion != FALSE;
    loader_ = std::make_unique<ThumbnailLoader>(window_, kThumbnailReady);
    ScanFolder();
    return true;
}

void MainWindow::Activate() {
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
}

void MainWindow::Refresh() {
    LayOut();
    SetMood();
    StartAnimation();
    InvalidateRect(window_, nullptr, FALSE);
}

void MainWindow::ReloadFolder() {
    thumbnails_.clear();
    bitmaps_.clear();
    large_.clear();
    largeBitmaps_.clear();
    moods_.clear();
    scroll_ = 0;
    Refresh();
    ScanFolder();
}

void MainWindow::ApplyTheme() {
    const bool light = SystemUsesLightTheme();
    theme_ = light ? Theme{Rgb(0xFAFAFC), Rgb(0xF0F1F6), Rgb(0xFFFFFF), Rgb(0xECEDF4), Rgb(0xDDDFE8), Rgb(0x191A20),
                           Rgb(0x5B5F6E), Rgb(0x4C5BE0), Rgb(0x8A45D6), Rgb(0xFFFFFF), Rgb(0xFFF0D2),
                           Rgb(0xDDF3E4)}
                   : Theme{Rgb(0x14151A), Rgb(0x1B1C23), Rgb(0x22242C), Rgb(0x2D3039), Rgb(0x353844), Rgb(0xF2F3F7),
                           Rgb(0xA0A5B5), Rgb(0x8E9BFF), Rgb(0xC48BFF), Rgb(0x11131C), Rgb(0x43351A),
                           Rgb(0x1C3B2A)};
    // Panels let some of the backdrop through.
    theme_.sidebar.a = light ? 0.55f : 0.42f;
    theme_.card.a = light ? 0.72f : 0.58f;
    theme_.hover.a = light ? 0.90f : 0.80f;
    theme_.border = light ? D2D1::ColorF(0x1A1C2C, 0.12f) : D2D1::ColorF(0xFFFFFF, 0.10f);
    ambience_ = light ? 0.30f : 0.50f;
    const auto mood = moods_.find(shown_);
    if (mood != moods_.end() && mood->second.colorful) {
        const float lightness = light ? 0.42f : 0.74f;
        theme_.accent = Rgb(HslToRgb(mood->second.hue, light ? 0.70f : 0.88f, lightness));
        theme_.accent2 = Rgb(HslToRgb(mood->second.hue2, light ? 0.70f : 0.88f, lightness));
    }
    const BOOL dark = !light;
    DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    // The title bar continues the backdrop, and the window's edge takes the accent.
    D2D1_COLOR_F top = theme_.window;
    COLORREF edge = DWMWA_COLOR_DEFAULT;
    const auto ref = [](const D2D1_COLOR_F& c) {
        return RGB(std::lround(c.r * 255), std::lround(c.g * 255), std::lround(c.b * 255));
    };
    if (mood != moods_.end() && !mood->second.blurred.empty()) {
        float sum[3]{};
        for (UINT x = 0; x < Mood::kWidth; ++x) {
            for (int c = 0; c < 3; ++c) sum[c] += mood->second.blurred[x * 4 + c] / 255.0f / Mood::kWidth;
        }
        top = Mix(top, {sum[2], sum[1], sum[0], 1}, ambience_);
        if (mood->second.colorful) edge = ref(Mix(top, theme_.accent, 0.55f));
    }
    const COLORREF caption = ref(top);
    DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &edge, sizeof(edge));
    accent_.Reset();  // Made again in the new colors.
}

// Lists the folder when the window opens or comes back to the front. It runs on its own
// thread because a big folder can take a moment, and never while the window is closed.
void MainWindow::ScanFolder() {
    ++scan_;
    std::thread([window = window_, folder = app_.Config().folder, scan = scan_] {
        auto files = std::make_unique<std::vector<std::wstring>>(ListVideos(folder));
        if (PostMessageW(window, kScanDone, scan, reinterpret_cast<LPARAM>(files.get()))) files.release();
    }).detach();
}

void MainWindow::OnDrop(HDROP drop) {
    std::wstring video;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count && video.empty(); ++i) {
        std::wstring path(DragQueryFileW(drop, i, nullptr, 0), L'\0');
        DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size() + 1));
        if (IsVideo(path.c_str()) && FileExists(path)) video = path;
    }
    DragFinish(drop);
    if (video.empty()) {
        app_.Report(L"That is not an MP4 file. Drop an MP4 to use it as your wallpaper.");
    } else {
        page_ = Page::Wallpapers;
        scroll_ = 0;
        KillTimer(window_, kUsage);
        app_.Apply(video);
    }
}

// The monitor's scale, and more in a very large window, so text and buttons do not look lost in it.
float MainWindow::Dpi() const {
    RECT r{};
    GetClientRect(window_, &r);
    const float dpi = static_cast<float>(GetDpiForWindow(window_));
    const float zoom = std::min(r.right / kRoomyWidth, r.bottom / kRoomyHeight) * 96 / dpi;
    return dpi * std::clamp(std::floor(zoom * 20) / 20, 1.0f, 2.2f);  // In steps, so resizing stays calm.
}

D2D1_SIZE_F MainWindow::Size() const {
    RECT r{};
    GetClientRect(window_, &r);
    const float scale = 96.0f / Dpi();
    return {r.right * scale, r.bottom * scale};
}

float MainWindow::Measure(const std::wstring& text, IDWriteTextFormat* format) const {
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format, 4000, 100,
                                            &layout))) {
        layout->GetMetrics(&metrics);
    }
    return std::ceil(metrics.widthIncludingTrailingWhitespace);
}

float MainWindow::ButtonWidth(const Control& c) const {
    const float text = c.text.empty() ? 0 : Measure(c.text, body_.Get());
    if (c.look == Look::Toggle) return 46;
    if (c.look == Look::Segment) return text + 32;
    return (*c.icon ? (text > 0 ? text + 52 : 40) : text + 28);
}

void MainWindow::Add(Control c) { controls_.push_back(std::move(c)); }

// Places controls in a row that ends at `right`, keeping left-to-right order for Tab.
void MainWindow::AddRight(float right, float y, std::vector<Control> items) {
    float x = right + kGap;
    for (const Control& c : items) x -= ButtonWidth(c) + kGap;
    const float gap = items.front().look == Look::Segment ? 0 : kGap;  // Segments touch.
    x += (kGap - gap) * static_cast<float>(items.size() - 1);
    for (Control& c : items) {
        c.rect = {x, y, x + ButtonWidth(c), y + kButton};
        x = c.rect.right + gap;
        Add(std::move(c));
    }
}

// One setting. Returns the top of the next one. Its buttons go below the text if they leave no room for it.
float MainWindow::AddRow(float y, const wchar_t* icon, std::wstring title, std::wstring detail,
                         std::vector<Control> items) {
    const float gap = items.empty() || items.front().look == Look::Segment ? 0 : kGap;
    float buttons = -gap;
    for (const Control& c : items) buttons += ButtonWidth(c) + gap;
    const float text = right_ - left_ - 68 - 16;
    const bool stacked = !items.empty() && items.front().look != Look::Toggle && text - buttons - 16 < 260;
    const float room = stacked || items.empty() ? text : text - buttons - 16;
    const bool twoLines = Measure(detail, small_.Get()) > room;
    const float textBottom = y + kRow - 8 + (twoLines ? 16 : 0);
    const float bottom = stacked ? textBottom + kButton + 10 : textBottom;
    rows_.push_back({{left_, y, right_, bottom}, icon, std::move(title), std::move(detail), textBottom, twoLines});
    if (stacked) {
        AddRight(left_ + 68 + buttons, textBottom - 2, std::move(items));
    } else if (!items.empty()) {
        AddRight(right_ - 16, (y + bottom - kButton) / 2, std::move(items));
    }
    return bottom + 8;
}

// The video shown for the current target, for the large preview.
std::wstring MainWindow::Current() const {
    for (const Monitor& m : app_.Monitors()) {
        if (!app_.Target().empty() && m.id != app_.Target()) continue;
        const std::wstring path = app_.Config().VideoFor(m.id);
        if (!path.empty() && FileExists(path)) return path;
    }
    return {};
}

// Rebuilds the list of controls from the app's state. Drawing, the mouse and the
// keyboard all use this list.
void MainWindow::LayOut() {
    if (!loader_) return;
    // Remember what had focus or was being clicked, as positions in the list can change.
    using Key = std::optional<std::pair<Action, size_t>>;
    const auto key = [&](int i) -> Key {
        if (i < 0 || i >= static_cast<int>(controls_.size())) return std::nullopt;
        return std::pair{controls_[i].action, controls_[i].index};
    };
    const auto find = [&](const Key& wanted) {
        for (int i = 0; wanted && i < static_cast<int>(controls_.size()); ++i) {
            if (key(i) == wanted) return i;
        }
        return -1;
    };
    const Key focused = key(focus_), pressed = key(pressed_);
    controls_.clear();
    rows_.clear();
    const D2D1_SIZE_F size = Size();
    narrow_ = size.width < kNarrow;
    wide_ = page_ == Page::Wallpapers && size.width >= kWide && size.height >= kWideHeight &&
            size.width >= size.height * 1.4f;
    side_ = narrow_ ? kSidebarNarrow : kSidebar;
    const float pad = narrow_ ? 16.0f : 24.0f, area = size.width - side_ - 2 * pad;
    const float column = std::min(area, page_ == Page::Settings ? kSettingsColumn
                                              : wide_                   ? kWideColumn
                                                                        : kColumn);
    left_ = side_ + pad + (area - column) / 2;
    right_ = left_ + column;

    const auto nav = [&](Action action, float y, const wchar_t* text, const wchar_t* icon, bool on) {
        Add({action, Look::Nav, {12, y, side_ - 12, y + 40}, text, icon, 0, on});
    };
    nav(Action::ShowWallpapers, 80, L"My wallpapers", kIconPictures, page_ == Page::Wallpapers);
    nav(Action::ShowSettings, 126, L"Settings", kIconSettings, page_ == Page::Settings);
    nav(Action::Exit, size.height - (narrow_ ? 52 : 84), L"Exit app", kIconExit, false);

    if (page_ == Page::Wallpapers) {
        LayOutWallpapers();
    } else {
        LayOutSettings();
    }
    if (!app_.Notice().empty()) {
        const D2D1_RECT_F bar = NoticeBar();
        AddRight(right_ - 6, (bar.top + bar.bottom - kButton) / 2, {{Action::Dismiss, Look::Button, {}, L"Dismiss"}});
    }

    focus_ = find(focused);
    pressed_ = find(pressed);
    hot_ = -1;
    POINT cursor{};
    if (GetCursorPos(&cursor) && WindowFromPoint(cursor) == window_ && ScreenToClient(window_, &cursor)) {
        hot_ = HitTest(MAKELPARAM(cursor.x, cursor.y));
    }
}

void MainWindow::LayOutWallpapers() {
    const D2D1_SIZE_F size = Size();
    const std::wstring current = Current();

    // Cards: videos in use from elsewhere first, then the folder.
    std::vector<std::wstring> all;
    for (const Monitor& m : app_.Monitors()) {
        const std::wstring path = app_.Config().VideoFor(m.id);
        const auto same = [&](const std::wstring& other) { return SamePath(other, path); };
        if (!path.empty() && (std::none_of(files_.begin(), files_.end(), same) || app_.IsHidden(path)) &&
            std::none_of(all.begin(), all.end(), same) && FileExists(path)) {
            all.push_back(path);
        }
    }
    std::copy_if(files_.begin(), files_.end(), std::back_inserter(all),
                 [&](const std::wstring& file) { return !app_.IsHidden(file); });
    const float notice = app_.Notice().empty() ? 0 : NoticeHeight() + 16;
    const int count = static_cast<int>(all.size());
    int columns = 2, rows = 0;
    float cardWidth = 0;
    if (wide_) {
        const float panel = std::clamp((right_ - left_) * 0.28f, 456.0f, 560.0f);
        const float edge = right_ - panel - 24, whole = (edge - left_) * 9 / 16;
        // As many quick settings as fit below the whole preview.
        const auto below = [](int n) { return n ? 50 + n * kRow - 8 : 0; };
        const float room = size.height - 32 - notice;
        int quick = 3;
        while (quick > 0 && whole + below(quick) > room) --quick;
        const float height = std::min(whole, room);
        // In the middle. A notice moves the page up only as far as it has to.
        const float spare = std::max(0.0f, room - height - below(quick));
        const float top = 16 + std::min((spare + notice) / 2, spare);
        hero_ = {left_, top, edge, top + height};
        float bottom = hero_.bottom;
        if (quick > 0) {
            const float right = std::exchange(right_, edge);  // Rows are as wide as the page.
            bottom = PowerRow(hero_.bottom + 50);
            if (quick > 1) bottom = AppsRow(bottom);
            if (quick > 2) bottom = StartupRow(bottom);
            right_ = right;
            bottom -= 8;
        }
        panel_ = {edge + 24, top, right_, bottom};
        cards_ = {panel_.left + 16, panel_.top + 16, panel_.right - 16, panel_.bottom};
        grid_ = {panel_.left, cards_.top + kButton + 4, panel_.right, panel_.bottom - 6};
        cardWidth = (cards_.right - cards_.left - kCardGap) / 2;
        rows = count / columns + 1;  // With the tile for adding one.
    } else {
        const float area = right_ - left_;
        const float cardMin = std::min(kCardMin, (area - kCardGap) / 2);
        const int most = std::max(1, static_cast<int>((area + kCardGap) / (cardMin + kCardGap)));
        const auto widthFor = [&](int n) { return (area - kCardGap * (n - 1)) / n; };
        const auto rowsFor = [&](int n) { return (count + n - 1) / n; };
        // What is left for the preview once every row of cards is shown.
        const auto roomFor = [&](int n) {
            const int r = std::max(1, rowsFor(n));
            return size.height - 16 - (18 + kButton + 4 + 12 + r * (widthFor(n) * 5 / 8 + kCardGap) + 4);
        };
        const float whole = std::max(180.0f, area * 9 / 16);  // Shows a normal video without cropping.
        // The largest cards that fit below the whole preview, or else as many as possible in a row.
        columns = 1;
        while (columns < most && (widthFor(columns) > kCardMax || roomFor(columns) < whole)) ++columns;
        cardWidth = widthFor(columns);
        rows = rowsFor(columns);
        const float least = std::min(whole, std::clamp(size.height * 0.42f, 180.0f, kHeroMin));
        const float height = std::max(least, std::min(whole, rows <= 1 || roomFor(columns) >= whole
                                                                 ? roomFor(columns) - notice
                                                                 : std::clamp(size.height * 0.48f, least, kHeroMax)));
        hero_ = {left_, 16, right_, 16 + height};
        cards_ = {left_, hero_.bottom + 18, right_, size.height};
        grid_ = {side_, cards_.top + kButton + 4, size.width, size.height - notice};
    }
    const float cardHeight = cardWidth * 5 / 8;
    const float left = hero_.left, right = hero_.right, area = right - left;
    if (app_.HasWallpaper()) {
        Control pause{Action::Pause, Look::Glass, {}, app_.UserPaused() ? L"Resume" : L"Pause",
                      app_.UserPaused() ? kIconPlay : kIconPause};
        Control remove{Action::Remove, Look::Glass, {}, L"Remove", kIconRemove};
        remove.enabled = !current.empty();
        const float y = hero_.bottom - 20 - kButton;
        pause.rect = {left + 20, y, left + 20 + ButtonWidth(pause), y + kButton};
        remove.rect = {pause.rect.right + kGap, y, pause.rect.right + kGap + ButtonWidth(remove), y + kButton};
        Add(pause);
        Add(remove);
        std::vector<Control> fits;
        const wchar_t* names[] = {L"Fill", L"Fit", L"Stretch"};
        for (size_t i = 0; i < 3; ++i) {
            fits.push_back({Action::Fit, Look::Segment, {}, names[i], L"", i,
                            static_cast<size_t>(app_.Config().fit) == i});
        }
        AddRight(right - 24, y, std::move(fits));
    }
    chipLimit_ = right - 20;
    if (app_.Monitors().size() > 1) {
        std::vector<Control> targets{{Action::Target, Look::Segment, {}, L"All monitors", L"", 0,
                                      app_.Target().empty()}};
        for (size_t i = 0; i < app_.Monitors().size(); ++i) {
            const Monitor& m = app_.Monitors()[i];
            targets.push_back({Action::Target, Look::Segment, {}, m.name, L"", i + 1, app_.Target() == m.id});
        }
        const auto width = [&] {
            float sum = 0;
            for (const Control& c : targets) sum += ButtonWidth(c);
            return sum;
        };
        if (width() > area - 48) {  // Short names in a narrow window.
            targets[0].text = L"All";
            for (size_t i = 1; i < targets.size(); ++i) targets[i].text = std::to_wstring(i);
        }
        // Next to the status, or below it if there is no room.
        const bool below = width() + Measure(app_.Status(), small_.Get()) + 42 + 60 > area;
        chipLimit_ = below ? right - 20 : right - 24 - width() - 16;
        AddRight(right - 24, hero_.top + (below ? 58 : 20), std::move(targets));
    }

    const bool noFolder = app_.Config().folder.empty();
    AddRight(cards_.right, cards_.top, {{noFolder ? Action::ChangeFolder : Action::OpenFolder, Look::Button, {},
                                         noFolder ? L"Select folder" : L"Open folder", kIconFolder},
                                        {Action::Choose, Look::Primary, {}, L"Select wallpaper", kIconAdd}});

    contentHeight_ = rows * (cardHeight + kCardGap) + 12;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, contentHeight_ - (grid_.bottom - grid_.top)));
    bool missing = false;
    for (size_t i = 0; i < all.size(); ++i) {
        const float x = cards_.left + static_cast<int>(i % columns) * (cardWidth + kCardGap);
        const float y = grid_.top + 12 + static_cast<int>(i / columns) * (cardHeight + kCardGap) - scroll_;
        Add({Action::Card, Look::Card, {x, y, x + cardWidth, y + cardHeight}, all[i], L"", i, app_.IsActive(all[i])});
        if (!app_.IsActive(all[i]) && !app_.Config().folder.empty()) {
            Add({Action::Hide, Look::Corner, {x + cardWidth - kCorner - 10, y + 10, x + cardWidth - 10, y + 10 + kCorner},
                 all[i], kIconClose, i});
        }
        missing |= !thumbnails_.contains(all[i]);
    }
    if (const int last = static_cast<int>(all.size()) % columns; last != 0 || (wide_ && count > 0)) {  // Fills the row.
        const float x = cards_.left + last * (cardWidth + kCardGap);
        const float y = grid_.top + 12 + (rows - 1) * (cardHeight + kCardGap) - scroll_;
        Add({Action::Choose, Look::Tile, {x, y, x + cardWidth, y + cardHeight}, L"Add a wallpaper", kIconAdd, 1});
    }
    // Loaded once per wallpaper. Asked for again as long as nothing has come back.
    const auto large = large_.find(current);
    const bool wantLarge = !current.empty() && large == large_.end();
    missing |= wantLarge;
    const bool waiting = large != large_.end() && large->second.path.empty();
    if (wantLarge) large_[current];
    if (missing) {
        // Replaces the previous request, so ask again for anything it had not finished.
        std::vector<std::wstring> queue;
        for (const auto& path : all) {
            thumbnails_[path].path = path;
            if (thumbnails_[path].pixels.empty() && !bitmaps_.contains(path)) queue.push_back(path);
        }
        loader_->Load(wantLarge || waiting ? current : std::wstring{}, std::move(queue));
    }
}

// These three are also below the preview in a wide window.
float MainWindow::StartupRow(float y) {
    return AddRow(y, kIconPower, L"Start with Windows", L"Bring your wallpaper back when you sign in",
                  {{Action::Startup, Look::Toggle, {}, L"", L"", 0, StartsWithWindows()}});
}

float MainWindow::AppsRow(float y) {
    std::wstring apps;
    for (const std::wstring& exe : app_.Config().pauseApps) apps += (apps.empty() ? L"" : L", ") + AppTitle(exe);
    return AddRow(y, kIconApps, L"Pause for apps",
        apps.empty() ? L"Pause while an app you choose is open, even in a small window" : L"Pauses while open: " + apps,
        {{Action::PauseApps, Look::Button, {}, L"Choose apps"}});
}

float MainWindow::PowerRow(float y) {
    const wchar_t* powerNames[] = {L"Original", L"Balanced", L"Lowest"};
    const wchar_t* powerDetails[] = {L"Plays the video as it is. Uses the most power.",
                                     L"Fits the video to your monitor. Looks the same, uses less.",
                                     L"Also limits it to 30 fps. Less smooth, uses the least."};
    std::vector<Control> powers;
    for (size_t i = 0; i < 3; ++i) {
        powers.push_back({Action::Power, Look::Segment, {}, powerNames[i], L"", i,
                          static_cast<size_t>(app_.Config().power) == i});
    }
    return AddRow(y, kIconSpeed, L"Power use", powerDetails[static_cast<size_t>(app_.Config().power)], std::move(powers));
}

void MainWindow::LayOutSettings() {
    const size_t first = controls_.size();
    float y = 80 - scroll_;
    const auto row = [&](const wchar_t* icon, const wchar_t* title, std::wstring detail, std::vector<Control> items) {
        y = AddRow(y, icon, title, std::move(detail), std::move(items));
    };
    y = StartupRow(y);
    if (HasBattery()) {
        row(kIconBattery, L"Pause on battery", L"Stop the video while your laptop is unplugged",
            {{Action::Battery, Look::Toggle, {}, L"", L"", 0, app_.Config().pauseOnBattery}});
    }
    row(kIconKeyboard, L"Pause shortcut",
        app_.ShortcutTaken() ? L"Another app already uses Ctrl + Alt + P"
                             : L"Press Ctrl + Alt + P anywhere to pause or resume",
        {{Action::Shortcut, Look::Toggle, {}, L"", L"", 0, app_.Config().shortcut}});
    y = AppsRow(y);
    y = PowerRow(y);
    if (app_.Config().folder.empty()) {
        row(kIconFolder, L"Wallpaper folder", L"No folder selected",
            {{Action::ChangeFolder, Look::Button, {}, L"Select folder"}});
    } else {
        std::vector<Control> items{{Action::OpenFolder, Look::Button, {}, L"Open"},
                                   {Action::ChangeFolder, Look::Button, {}, L"Change\u2026"}};
        if (const size_t hidden = app_.Config().hidden.size()) {
            items.insert(items.begin(), {Action::ShowHidden, Look::Button, {}, L"Show " + std::to_wstring(hidden) + L" hidden"});
        }
        row(kIconFolder, L"Wallpaper folder", app_.Config().folder, std::move(items));
    }
    Control update{Action::Update, Look::Primary, {}, app_.UpdateBusy() ? L"Working\u2026" : L"Check for updates"};
    update.enabled = !app_.UpdateBusy();
    row(kIconUpdate, L"Updates", L"You have version " APP_VERSION L". The app only goes online when you click this.",
        {update});
    y = AddRow(y, kIconUsage, L"Usage right now", usage_.empty() ? L"Measuring\u2026" : usage_, {});

    // Scrolls when the window is too short for every setting.
    grid_ = {side_, kSettingsTop, Size().width, Size().height - (app_.Notice().empty() ? 0 : NoticeHeight() + 16)};
    contentHeight_ = y + scroll_ - kSettingsTop + 8;
    const float wanted = scroll_;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, contentHeight_ - (grid_.bottom - grid_.top)));
    if (const float move = wanted - scroll_; move != 0) {
        for (size_t i = first; i < controls_.size(); ++i) {
            controls_[i].rect.top += move;
            controls_[i].rect.bottom += move;
        }
        for (Row& r : rows_) {
            r.rect.top += move;
            r.rect.bottom += move;
            r.textBottom += move;
        }
    }
}

// CPU and RAM of this app, measured every two seconds while Settings is showing.
void MainWindow::UpdateUsage() {
    FILETIME created, ended, kernel, user;
    PROCESS_MEMORY_COUNTERS memory{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user) ||
        !GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
        return;
    }
    const auto ticks = [](const FILETIME& t) { return static_cast<ULONGLONG>(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    const ULONGLONG cpu = ticks(kernel) + ticks(user), now = GetTickCount64();
    if (usageTime_ && now > usageTime_) {
        const double percent = static_cast<double>(cpu - usageCpu_) / 100.0 / static_cast<double>(now - usageTime_) /
                               GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        wchar_t text[96];
        swprintf_s(text, L"CPU %.1f%%, RAM %zu MB. This includes the open window.", percent,
                   memory.WorkingSetSize / (1024 * 1024));
        usage_ = text;
        LayOut();
        InvalidateRect(window_, nullptr, FALSE);
    }
    usageCpu_ = cpu;
    usageTime_ = now;
}

// ---------------------------------------------------------------- drawing

bool MainWindow::CreateTarget() {
    if (target_ && accent_ && logoDpi_ == Dpi()) return true;
    const auto gradient = [&](D2D1_COLOR_F from, D2D1_COLOR_F to, ComPtr<ID2D1LinearGradientBrush>& out) {
        const D2D1_GRADIENT_STOP stops[] = {{0, from}, {1, to}};
        ComPtr<ID2D1GradientStopCollection> collection;
        return Ok(target_->CreateGradientStopCollection(stops, 2, &collection), L"GradientStops") &&
               Ok(target_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({}, {}), collection.Get(),
                                                     &out),
                  L"CreateLinearGradientBrush");
    };
    const auto brushes = [&] {
        return gradient(theme_.accent, theme_.accent2, accent_) &&
               gradient(D2D1::ColorF(0x07080C, 0.55f), D2D1::ColorF(0x07080C, 0.0f), shade_) &&
               gradient(D2D1::ColorF(0x07080C, 0.0f), D2D1::ColorF(0x07080C, 0.74f), shadeUp_);
    };
    const auto light = [&] {
        const D2D1_GRADIENT_STOP stops[] = {{0, D2D1::ColorF(0xFFFFFF, 0.22f)}, {1, D2D1::ColorF(0xFFFFFF, 0)}};
        ComPtr<ID2D1GradientStopCollection> collection;
        return Ok(target_->CreateGradientStopCollection(stops, 2, &collection), L"GradientStops") &&
               Ok(target_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({}, {}, 260, 260),
                                                     collection.Get(), &spotlight_),
                  L"CreateRadialGradientBrush");
    };
    // The app icon, at the exact pixel size it is drawn.
    const auto logo = [&] {
        logoDpi_ = Dpi();
        const int pixels = static_cast<int>(std::lround(36 * logoDpi_ / 96));
        HICON icon = nullptr;
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmap> source;
        ComPtr<IWICBitmapSource> converted;
        if (Ok(LoadIconWithScaleDown(app_.Instance(), MAKEINTRESOURCEW(IDI_APP), pixels, pixels, &icon), L"Logo") &&
            Ok(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)), L"WIC") &&
            Ok(wic->CreateBitmapFromHICON(icon, &source), L"CreateBitmapFromHICON") &&
            Ok(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, source.Get(), &converted), L"Convert")) {
            Ok(target_->CreateBitmapFromWicBitmap(converted.Get(), &logo_), L"CreateBitmapFromWicBitmap");
        }
        if (icon) DestroyIcon(icon);
    };
    if (target_) {
        if (logoDpi_ != Dpi()) logo();
        return brushes();
    }
    const bool ok = CreateDevices() &&
           Ok(target_->CreateSolidColorBrush(theme_.text, &brush_), L"CreateSolidColorBrush") &&
                    brushes() && light() &&
           Ok(d2d_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                  D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, 10,
                                                                  D2D1_DASH_STYLE_DASH),
                                      nullptr, 0, &dashes_),
              L"CreateStrokeStyle");
    if (ok) logo();
    return ok;
}

bool MainWindow::CreateDevices() {
    ComPtr<ID3D11Device> d3d;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Device> device;
    HRESULT made = E_FAIL;
    for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        made = D3D11CreateDevice(nullptr, type, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, nullptr, 0,
                                 D3D11_SDK_VERSION, &d3d, nullptr, nullptr);
        if (SUCCEEDED(made)) break;
    }
    return Ok(made, L"D3D11CreateDevice for the window") && Ok(d3d.As(&dxgi), L"IDXGIDevice") &&
           Ok(d2d_->CreateDevice(dxgi.Get(), &device), L"ID2D1Device") &&
           Ok(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &target_), L"CreateDeviceContext") &&
           Ok(DCompositionCreateDevice2(device.Get(), IID_PPV_ARGS(&composition_)), L"DCompositionCreateDevice2") &&
           Ok(composition_->CreateTargetForHwnd(window_, TRUE, &root_), L"CreateTargetForHwnd") &&
           Ok(composition_->CreateVisual(&visual_), L"CreateVisual") && Ok(root_->SetRoot(visual_.Get()), L"SetRoot");
}

// Makes the surface match the window and starts drawing to it.
bool MainWindow::BeginFrame(ComPtr<ID2D1DeviceContext>& frame) {
    RECT client{};
    GetClientRect(window_, &client);
    if (IsRectEmpty(&client) || !CreateTarget()) return false;
    if (!surface_ || surfaceSize_.cx != client.right || surfaceSize_.cy != client.bottom) {
        surface_.Reset();
        surfaceSize_ = {client.right, client.bottom};
        if (!Ok(composition_->CreateSurface(static_cast<UINT>(client.right), static_cast<UINT>(client.bottom),
                                            DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE, &surface_),
                L"CreateSurface for the window") ||
            !Ok(visual_->SetContent(surface_.Get()), L"SetContent")) {
            surface_.Reset();
            return false;
        }
    }
    POINT at{};
    if (!Ok(surface_->BeginDraw(nullptr, IID_PPV_ARGS(&frame), &at), L"BeginDraw for the window")) return false;
    const float dpi = Dpi();
    frame->SetDpi(dpi, dpi);
    origin_ = {at.x * 96 / dpi, at.y * 96 / dpi};
    return true;
}

// Draws what follows a little lower than its place.
void MainWindow::Move(float down) {
    target_->SetTransform(D2D1::Matrix3x2F::Translation(origin_.x, origin_.y + down));
}

void MainWindow::Fill(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color) {
    brush_->SetColor(color);
    target_->FillRoundedRectangle({rect, radius, radius}, brush_.Get());
}

void MainWindow::Outline(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& color, float width) {
    brush_->SetColor(color);
    const float i = width / 2;
    target_->DrawRoundedRectangle({{r.left + i, r.top + i, r.right - i, r.bottom - i}, radius, radius}, brush_.Get(),
                                  width);
}

void MainWindow::Text(const std::wstring& text, IDWriteTextFormat* format, D2D1_RECT_F rect,
                      const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align) {
    if (rect.right <= rect.left) return;
    brush_->SetColor(color);
    format->SetTextAlignment(align);
    target_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush_.Get(),
                      D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void MainWindow::Wrapped(const std::wstring& text, IDWriteTextFormat* format, D2D1_RECT_F rect,
                         const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align) {
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    Text(text, format, rect, color, align);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

// A notice that does not fit on one line gets a second one.
float MainWindow::NoticeHeight() const {
    return Measure(app_.Notice(), body_.Get()) > right_ - left_ - 130 ? kNotice + 18 : kNotice;
}

D2D1_RECT_F MainWindow::NoticeBar() const {
    const float bottom = Size().height - 12;
    return {left_, bottom - NoticeHeight(), right_, bottom};
}

ComPtr<ID2D1Bitmap> MainWindow::Upload(Thumbnail& t) {
    ComPtr<ID2D1Bitmap> bitmap;
    target_->CreateBitmap({t.width, t.height}, t.pixels.data(), t.width * 4,
                          D2D1::BitmapProperties(
                              D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                          &bitmap);
    std::vector<BYTE>().swap(t.pixels);  // The GPU has it now.
    return bitmap;
}

ID2D1Bitmap* MainWindow::Bitmap(const std::wstring& path) {
    const auto done = bitmaps_.find(path);
    if (done != bitmaps_.end()) return done->second.Get();
    const auto it = thumbnails_.find(path);
    if (it == thumbnails_.end() || it->second.pixels.empty()) return nullptr;
    return (bitmaps_[path] = Upload(it->second)).Get();
}

// The larger picture if it is there, or the card's until it is.
ID2D1Bitmap* MainWindow::Preview(const std::wstring& path) {
    const auto it = large_.find(path);
    if (it != large_.end() && !it->second.pixels.empty()) largeBitmaps_[path] = Upload(it->second);
    const auto done = largeBitmaps_.find(path);
    return done != largeBitmaps_.end() && done->second ? done->second.Get() : Bitmap(path);
}

// Fills a rounded rectangle with the picture, cropped to its shape. Keeps more of the
// top than the bottom, because that is where faces and skylines usually are.
void MainWindow::Picture(ID2D1Bitmap* bitmap, const D2D1_RECT_F& r, float radius, float zoom, float opacity,
                         D2D1_POINT_2F shift) {
    ComPtr<ID2D1BitmapBrush> brush;
    if (FAILED(target_->CreateBitmapBrush(bitmap, &brush))) return;
    const D2D1_SIZE_F s = bitmap->GetSize();
    const float w = r.right - r.left, h = r.bottom - r.top, scale = std::max(w / s.width, h / s.height) * zoom;
    brush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    brush->SetOpacity(opacity);
    brush->SetTransform(D2D1::Matrix3x2F(scale, 0, 0, scale, r.left + (w - s.width * scale) / 2 + shift.x,
                                         r.top + (h - s.height * scale) * 0.35f + shift.y));
    target_->FillRoundedRectangle({r, radius, radius}, brush.Get());
}

void MainWindow::Shade(ID2D1LinearGradientBrush* brush, D2D1_POINT_2F from, D2D1_POINT_2F to, const D2D1_RECT_F& r,
                       float radius) {
    brush->SetStartPoint(from);
    brush->SetEndPoint(to);
    target_->FillRoundedRectangle({r, radius, radius}, brush);
}

// A soft light around a shape, from a few faint outlines.
void MainWindow::Glow(const D2D1_RECT_F& r, float radius, float strength) {
    for (int i = 1; i <= 6; ++i) {
        const float step = static_cast<float>(i) * 1.6f;
        Outline(Grow(r, step), radius + step, Fade(theme_.accent, strength * 0.20f / static_cast<float>(i)), 2.2f);
    }
}

// A soft shadow just below a shape, so it seems to float.
void MainWindow::Shadow(const D2D1_RECT_F& r, float radius, float strength) {
    for (int i = 5; i >= 1; --i) {
        const float step = static_cast<float>(i) * 1.8f;
        D2D1_RECT_F s = Grow(r, step);
        s.top += 5;
        s.bottom += 5;
        Fill(s, radius + step, D2D1::ColorF(0x05060A, strength / 5));
    }
}

// The highlight that slides between the options of one setting.
void MainWindow::DrawSlider(Action action) {
    D2D1_RECT_F all{};
    for (const Control& c : controls_) {
        if (c.action != action || c.look != Look::Segment) continue;
        if (all.right == 0) all = c.rect;
        all.right = c.rect.right;
    }
    if (all.right == 0) return;
    Fill(Grow(all, 4), kPill + 4, D2D1::ColorF(0x12141B, 0.72f));
    Outline(Grow(all, 4), kPill + 4, D2D1::ColorF(0xFFFFFF, 0.18f), 1);
    const auto slider = sliders_.find(action);
    if (slider != sliders_.end()) FillAccent(slider->second.rect, kPill, 1);
}

// ---------------------------------------------------------------- color and motion

// Follows the current wallpaper: its picture, a blurred backdrop, and accents from its colors.
void MainWindow::SetMood() {
    const std::wstring current = Current();
    if (current != shown_) {
        previous_ = std::exchange(shown_, current);
        backdropBefore_ = std::exchange(backdrop_, nullptr);
        fade_ = motion_ ? 0.0f : 1.0f;
        ApplyTheme();
    } else if (!backdrop_ && moods_.contains(shown_)) {
        ApplyTheme();  // The thumbnail has just arrived.
    }
}

void MainWindow::PaintBackdrop() {
    const D2D1_SIZE_F size = Size();
    const D2D1_RECT_F all{0, 0, size.width, size.height};
    target_->Clear(theme_.window);
    const auto mood = moods_.find(shown_);
    if (!backdrop_ && mood != moods_.end() && !mood->second.blurred.empty()) {
        target_->CreateBitmap({Mood::kWidth, Mood::kHeight}, mood->second.blurred.data(), Mood::kWidth * 4,
                              D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                       D2D1_ALPHA_MODE_IGNORE)),
                              &backdrop_);
    }
    const float t = Ease(fade_);
    if (backdropBefore_ && t < 1) target_->DrawBitmap(backdropBefore_.Get(), all, ambience_ * (1 - t));
    if (backdrop_) target_->DrawBitmap(backdrop_.Get(), all, ambience_ * t);
    brush_->SetColor(theme_.sidebar);
    target_->FillRectangle({0, 0, side_, size.height}, brush_.Get());
    brush_->SetColor(theme_.border);
    target_->DrawLine({side_, 0}, {side_, size.height}, brush_.Get(), 1);
}

float MainWindow::Lit(size_t index) const {
    const Control& c = controls_[index];
    const auto it = lit_.find(static_cast<int>(c.action) * 1000 + static_cast<int>(c.index));
    return it == lit_.end() ? 0 : it->second;
}

void MainWindow::StartAnimation() {
    if (!animating_) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        lastFrame_ = now.QuadPart;
        animating_ = SetTimer(window_, kAnimate, kFrameMs, nullptr) != 0;
        InvalidateRect(window_, nullptr, FALSE);
    }  // Otherwise the timer already redraws, so quick mouse movement adds no frames.
    if (!motion_ || !animating_) Animate();
}

// Moves everything a little closer to where it should be. Stops the timer once it is there.
void MainWindow::Animate() {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const float elapsed = motion_ ? std::min(0.05f, static_cast<float>(now.QuadPart - lastFrame_) /
                                                        static_cast<float>(frequency.QuadPart))
                                  : 10.0f;
    lastFrame_ = now.QuadPart;
    bool moving = false;
    const auto approach = [&](float& value, float goal, float seconds) {
        const float step = elapsed / seconds;
        value = std::abs(goal - value) <= step ? goal : value + (goal > value ? step : -step);
        moving |= value != goal;
    };
    std::map<int, float> lit;  // Rebuilt, so controls that are gone are forgotten.
    for (size_t i = 0; i < controls_.size(); ++i) {
        const Control& c = controls_[i];
        const int id = static_cast<int>(c.action) * 1000 + static_cast<int>(c.index);
        float value = Lit(i);
        const bool button = hot_ == static_cast<int>(i) + 1 && c.look == Look::Card &&
                            i + 1 < controls_.size() && controls_[i + 1].look == Look::Corner;
        approach(value, (hot_ == static_cast<int>(i) || button) && c.enabled ? 1.0f : 0.0f, 0.14f);
        if (c.look == Look::Nav && c.on) {
            const float pull = nav_ < 0 ? 1 : 1 - std::exp(-elapsed * 16);
            nav_ = Mix(nav_, c.rect.top, pull);
            if (std::abs(nav_ - c.rect.top) < 0.3f) {
                nav_ = c.rect.top;
            } else {
                moving = true;
            }
        }
        if (value > 0) lit[id] = value;
        if (c.look == Look::Toggle) {
            approach(switched_.try_emplace(id, c.on ? 1.0f : 0.0f).first->second, c.on ? 1.0f : 0.0f, 0.16f);
        }
        if (c.look == Look::Segment && c.on) {
            const auto [it, fresh] = sliders_.try_emplace(c.action, Slider{c.index, c.rect});
            Slider& s = it->second;
            const bool moved = s.rect.top != c.rect.top;  // The window was resized: just follow.
            const float pull = fresh || moved ? 1 : 1 - std::exp(-elapsed * 18);
            s.selected = c.index;
            s.rect = {Mix(s.rect.left, c.rect.left, pull), c.rect.top, Mix(s.rect.right, c.rect.right, pull),
                      c.rect.bottom};
            if (std::abs(s.rect.left - c.rect.left) < 0.3f && std::abs(s.rect.right - c.rect.right) < 0.3f) {
                s.rect = c.rect;
            } else {
                moving = true;
            }
        }
    }
    lit_ = std::move(lit);
    const bool over = page_ == Page::Wallpapers && tracking_ && Contains(hero_, cursor_.x, cursor_.y);
    approach(spot_, over ? 1.0f : 0.0f, 0.25f);
    const D2D1_POINT_2F lean{over ? (cursor_.x - hero_.left) / (hero_.right - hero_.left) * 2 - 1 : 0,
                             over ? (cursor_.y - hero_.top) / (hero_.bottom - hero_.top) * 2 - 1 : 0};
    const float pull = 1 - std::exp(-elapsed * 7);
    pan_ = {Mix(pan_.x, lean.x, pull), Mix(pan_.y, lean.y, pull)};
    if (std::abs(pan_.x - lean.x) + std::abs(pan_.y - lean.y) < 0.004f) {
        pan_ = lean;
    } else {
        moving = true;
    }
    approach(fade_, 1, 0.45f);
    approach(enter_, 1, 0.28f);
    if (fade_ == 1) {
        backdropBefore_.Reset();
        const auto old = [&](const auto& entry) { return entry.first != shown_; };
        std::erase_if(large_, old);
        std::erase_if(largeBitmaps_, old);
    }
    if (!moving && animating_) {
        KillTimer(window_, kAnimate);
        animating_ = false;
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void MainWindow::FillAccent(const D2D1_RECT_F& r, float radius, float opacity) {
    accent_->SetStartPoint({r.left, r.top});
    accent_->SetEndPoint({r.right, r.bottom});
    accent_->SetOpacity(opacity);
    target_->FillRoundedRectangle({r, radius, radius}, accent_.Get());
}

void MainWindow::DrawCard(const Control& c, float lit) {
    lit = Ease(lit);
    D2D1_RECT_F r = Grow(c.rect, 2 * lit);
    r.top -= 3 * lit;  // Lifts a little towards the pointer.
    r.bottom -= 3 * lit;
    Shadow(r, 14, 0.22f + 0.20f * lit);
    if (c.on || lit > 0) Glow(r, 14, c.on ? 1 : lit * 0.8f);
    Fill(r, 14, theme_.card);
    ID2D1Bitmap* bitmap = Bitmap(c.text);
    if (bitmap) {
        Picture(bitmap, r, 14, 1 + 0.06f * lit);
        if (!c.on && lit > 0) Fill(r, 14, D2D1::ColorF(0x07080C, 0.28f * lit));
    } else {  // Without a picture, only the name tells it apart.
        Text(kIconPictures, bigIcon_.Get(), {r.left, r.top, r.right, r.bottom - 24}, theme_.muted,
             DWRITE_TEXT_ALIGNMENT_CENTER);
        Text(Title(c.text), small_.Get(), {r.left + 16, r.bottom - 40, r.right - 16, r.bottom - 8}, theme_.muted,
             DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (c.on) {
        const std::wstring badge = L"In use";
        const D2D1_RECT_F pill{r.left + 12, r.top + 12, r.left + 32 + Measure(badge, small_.Get()), r.top + 34};
        FillAccent(pill, 11, 1);
        Text(badge, small_.Get(), pill, theme_.onAccent, DWRITE_TEXT_ALIGNMENT_CENTER);
        accent_->SetStartPoint({r.left, r.top});
        accent_->SetEndPoint({r.right, r.bottom});
        accent_->SetOpacity(1);
        target_->DrawRoundedRectangle({Grow(r, -1), 13, 13}, accent_.Get(), 2.5f);
    } else {
        Outline(r, 14, Mix(D2D1::ColorF(0xFFFFFF, 0.12f), D2D1::ColorF(0xFFFFFF, 0.55f), lit), 1.2f);
        const D2D1_POINT_2F mid{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        const D2D1_RECT_F apply{mid.x - 42, mid.y - 18, mid.x + 42, mid.y + 18};
        if (lit > 0) {
            FillAccent(apply, 18, lit);
            Text(L"Apply", body_.Get(), apply, Fade(theme_.onAccent, lit), DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
}

void MainWindow::DrawControl(size_t index) {
    const Control& c = controls_[index];
    const float lit = Lit(index);
    const float mid = (c.rect.top + c.rect.bottom) / 2;
    D2D1_COLOR_F color = theme_.text;
    switch (c.look) {
        case Look::Card:
            DrawCard(c, lit);
            break;
        case Look::Corner: {
            // Always there, but clearer when the pointer or the keyboard is on the card.
            const bool focused = showFocus_ && focus_ == static_cast<int>(index);
            const float show = focused ? 1.0f : Mix(0.6f, 1.0f, std::max(lit, index ? Lit(index - 1) : 0.0f));
            Fill(c.rect, kCorner / 2, Fade(Mix(D2D1::ColorF(0x12141B, 0.72f), D2D1::ColorF(0xD8475A, 0.95f), lit), show));
            Outline(c.rect, kCorner / 2, D2D1::ColorF(0xFFFFFF, 0.30f * show), 1);
            Text(c.icon, icon_.Get(), c.rect, D2D1::ColorF(0xFFFFFF, show), DWRITE_TEXT_ALIGNMENT_CENTER);
            break;
        }
        case Look::Tile: {
            Fill(c.rect, 14, Fade(Mix(theme_.card, theme_.hover, lit), 0.55f));
            brush_->SetColor(Mix(Fade(theme_.muted, 0.45f), theme_.accent, lit));
            target_->DrawRoundedRectangle({Grow(c.rect, -1), 13, 13}, brush_.Get(), 1.5f, dashes_.Get());
            const float x = (c.rect.left + c.rect.right) / 2;
            const D2D1_RECT_F round{x - 21, mid - 34, x + 21, mid + 8};
            FillAccent(round, 21, 0.25f + 0.75f * lit);
            Text(c.icon, icon_.Get(), round, Mix(theme_.accent, theme_.onAccent, lit), DWRITE_TEXT_ALIGNMENT_CENTER);
            Text(c.text, body_.Get(), {c.rect.left, mid + 16, c.rect.right, mid + 36}, theme_.text,
                 DWRITE_TEXT_ALIGNMENT_CENTER);
            break;
        }
        case Look::Nav:
            if (lit > 0) Fill(c.rect, 10, Fade(theme_.hover, lit * (c.on ? 0.4f : 0.9f)));
            Text(c.icon, icon_.Get(),
                 narrow_ ? c.rect : D2D1_RECT_F{c.rect.left + 16, c.rect.top, c.rect.left + 40, c.rect.bottom},
                 c.on ? theme_.accent : Mix(theme_.muted, theme_.text, lit),
                 narrow_ ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
            if (!narrow_) Text(c.text, body_.Get(), {c.rect.left + 46, c.rect.top, c.rect.right - 8, c.rect.bottom}, theme_.text);
            break;
        case Look::Toggle: {
            const auto it = switched_.find(static_cast<int>(c.action) * 1000 + static_cast<int>(c.index));
            const float on = Ease(it == switched_.end() ? (c.on ? 1.0f : 0.0f) : it->second);
            const D2D1_RECT_F track{c.rect.right - 46, mid - 12, c.rect.right, mid + 12};
            if (on > 0) Glow(track, 12, on * 0.5f);
            Fill(track, 12, Fade(theme_.hover, 1 - on));
            Outline(track, 12, Fade(theme_.muted, 1 - on), 1);
            FillAccent(track, 12, on);
            brush_->SetColor(Mix(theme_.muted, theme_.onAccent, on));
            const float radius = 7 + lit;
            target_->FillEllipse({{Mix(track.left + 12, track.right - 12, on), mid}, radius, radius}, brush_.Get());
            break;
        }
        case Look::Segment:
            Text(c.text, body_.Get(), c.rect, c.on ? theme_.onAccent : Mix(Rgb(0xC9CDDA), Rgb(0xFFFFFF), lit),
                 DWRITE_TEXT_ALIGNMENT_CENTER);
            break;
        default: {
            if (c.look == Look::Primary) {
                if (c.enabled) Glow(c.rect, kPill, 0.35f + 0.65f * lit);
                FillAccent(c.rect, kPill, c.enabled ? 1.0f : 0.4f);
                if (lit > 0) Fill(c.rect, kPill, D2D1::ColorF(0xFFFFFF, 0.16f * lit));
                color = theme_.onAccent;
            } else if (c.look == Look::Glass) {  // On top of the preview, so it ignores the theme.
                Fill(c.rect, kPill, Mix(D2D1::ColorF(0x12141B, 0.60f), D2D1::ColorF(0x4A4F60, 0.80f), lit));
                Outline(c.rect, kPill, D2D1::ColorF(0xFFFFFF, 0.20f + 0.25f * lit), 1);
                color = Rgb(0xFFFFFF);
            } else {
                Fill(c.rect, kPill, Mix(theme_.card, theme_.hover, lit));
                Outline(c.rect, kPill, theme_.border, 1);
            }
            if (!c.enabled) color.a = 0.5f;
            D2D1_RECT_F label = c.rect;
            if (*c.icon) {
                Text(c.icon, icon_.Get(), {c.rect.left + 14, c.rect.top, c.rect.left + 32, c.rect.bottom}, color);
                label.left += 38;
            }
            Text(c.text, body_.Get(), label, color,
                 *c.icon ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    if (showFocus_ && focus_ == static_cast<int>(index)) Outline(Grow(c.rect, 3), c.look == Look::Card || c.look == Look::Tile || c.look == Look::Nav ? 16.0f : kPill + 3, theme_.text, 2);
}

// Drifting circles of light for the preview when there is no wallpaper yet.
void MainWindow::PaintOrbs() {
    ComPtr<ID2D1RoundedRectangleGeometry> shape;
    ComPtr<ID2D1Layer> layer;
    if (FAILED(d2d_->CreateRoundedRectangleGeometry({hero_, 18, 18}, &shape)) || FAILED(target_->CreateLayer(&layer))) {
        return;
    }
    target_->PushLayer(D2D1::LayerParameters(hero_, shape.Get()), layer.Get());
    const float w = hero_.right - hero_.left, h = hero_.bottom - hero_.top;
    constexpr struct { float x, y, size, light; } orbs[] = {
        {0.92f, 0.10f, 0.95f, 0.10f}, {0.78f, 0.85f, 0.60f, 0.12f}, {0.60f, 0.20f, 0.30f, 0.10f}, {0.95f, 0.75f, 0.22f, 0.20f}};
    for (const auto& orb : orbs) {
        brush_->SetColor(D2D1::ColorF(0xFFFFFF, orb.light));
        target_->FillEllipse({{hero_.left + w * orb.x, hero_.top + h * orb.y}, h * orb.size, h * orb.size}, brush_.Get());
    }
    target_->PopLayer();
}

void MainWindow::PaintHero() {
    const float left = hero_.left + 28, right = hero_.right - 28, middle = (hero_.top + hero_.bottom) / 2, t = Ease(fade_);
    const bool active = !shown_.empty();
    Shadow(hero_, 18, 0.34f);
    Glow(hero_, 18, 0.45f);
    ID2D1Bitmap* before = previous_.empty() ? nullptr : Preview(previous_);
    ID2D1Bitmap* bitmap = active ? Preview(shown_) : nullptr;
    FillAccent(hero_, 18, 1);
    if (!active) PaintOrbs();
    const D2D1_POINT_2F shift{-pan_.x * 9, -pan_.y * 6};
    if (before && t < 1) Picture(before, hero_, 18, 1.05f, bitmap ? 1 : 1 - t, shift);
    if (bitmap) Picture(bitmap, hero_, 18, 1.09f - 0.04f * t, t, shift);
    // Darkened only where there is text or a button, so the picture stays clear.
    if (!active) Shade(shade_.Get(), {hero_.left, 0}, {Mix(hero_.left, hero_.right, 0.75f), 0}, hero_, 18);
    if (active) Shade(shadeUp_.Get(), {0, hero_.bottom - 120}, {0, hero_.bottom}, hero_, 18);
    if (spot_ > 0) {
        spotlight_->SetCenter(cursor_);
        spotlight_->SetOpacity(spot_);
        target_->FillRoundedRectangle({hero_, 18, 18}, spotlight_.Get());
    }
    Outline(hero_, 18, D2D1::ColorF(0xFFFFFF, 0.16f), 1);

    if (!active) {
        Text(L"Select live wallpaper", display_.Get(), {left, middle - 38, right, middle + 4}, Rgb(0xFFFFFF));
        Text(L"Your Windows wallpaper is showing until you select one.", body_.Get(),
             {left, middle + 6, right, middle + 30}, Rgb(0xE3E5EE));
        return;
    }
    const D2D1_COLOR_F dot = StatusColor();
    const float next = Chip(hero_.left + 20, hero_.top + 20, app_.Status(), &dot);
    if (const Player* player = app_.Showing(shown_)) {
        const std::wstring video = std::to_wstring(player->output.cx) + L" \u00D7 " + std::to_wstring(player->output.cy) +
                                   L"  \u00B7  " + std::to_wstring(std::lround(player->rate)) + L" fps";
        if (next + kGap + Measure(video, small_.Get()) + 28 <= chipLimit_) Chip(next + kGap, hero_.top + 20, video);
    }
}

// Green while the video plays. Pausing is normal, so only loading and the like stand out.
D2D1_COLOR_F MainWindow::StatusColor() const {
    if (app_.Playing()) return Rgb(0x5BE49B);
    return app_.Status().starts_with(L"Paused") ? Rgb(0xB4BACB) : Rgb(0xFFC66B);
}

// A small label on the preview. Returns its right edge.
float MainWindow::Chip(float x, float y, const std::wstring& text, const D2D1_COLOR_F* dot) {
    const float start = x + (dot ? 28 : 14);
    const D2D1_RECT_F chip{x, y, start + Measure(text, small_.Get()) + 14, y + 28};
    Fill(chip, 14, D2D1::ColorF(0x12141B, 0.66f));
    Outline(chip, 14, D2D1::ColorF(0xFFFFFF, 0.16f), 1);
    if (dot) {
        brush_->SetColor(*dot);
        target_->FillEllipse({{x + 16, y + 14}, 4, 4}, brush_.Get());
    }
    Text(text, small_.Get(), {start, y, chip.right, y + 28}, Rgb(0xFFFFFF));
    return chip.right;
}

void MainWindow::PaintWallpapers() {
    PaintHero();
    DrawSlider(Action::Fit);
    DrawSlider(Action::Target);
    if (!rows_.empty()) {
        Text(L"Quick settings", heading_.Get(), {hero_.left, hero_.bottom + 18, hero_.right, hero_.bottom + 40}, theme_.text);
        PaintRows();
    }
    if (wide_) {
        Fill(panel_, 18, theme_.sidebar);
        Outline(panel_, 18, theme_.border, 1);
    }
    const float left = cards_.left, right = cards_.right;
    size_t count = 0;
    float limit = right;
    for (const Control& c : controls_) {
        count += c.look == Look::Card;
        if (c.action == Action::OpenFolder || c.action == Action::ChangeFolder) limit = c.rect.left - 16;
    }
    const float bar = cards_.top;
    Text(L"My wallpapers", heading_.Get(), {left, bar - 2, limit, bar + 20}, theme_.text);
    Text(count == 1 ? L"1 wallpaper" : std::to_wstring(count) + L" wallpapers", small_.Get(),
         {left, bar + 19, limit, bar + 36}, theme_.muted);

    // Cards scroll, so they are clipped to their area.
    target_->PushAxisAlignedClip(grid_, D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t i = 0; i < controls_.size(); ++i) {
        const Control& c = controls_[i];
        if (InGrid(c.look) && c.rect.bottom >= grid_.top && c.rect.top <= grid_.bottom) DrawControl(i);
    }
    if (count == 0) {
        const float mid = (grid_.top + grid_.bottom) / 2;
        Text(kIconPictures, bigIcon_.Get(), {left, mid - 66, right, mid - 30}, theme_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        Text(L"No wallpapers here yet", heading_.Get(), {left, mid - 24, right, mid}, theme_.text,
             DWRITE_TEXT_ALIGNMENT_CENTER);
        Wrapped(app_.Config().folder.empty() ? L"Drop an MP4 file here, select a wallpaper, or select a folder of MP4 files."
                                          : L"Drop an MP4 file here, select a wallpaper, or put MP4 files in your folder.",
             body_.Get(), {left, mid + 2, right, mid + (right - left < 600 ? 44 : 26)},
             theme_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    DrawScrollbar();
    target_->PopAxisAlignedClip();
}

void MainWindow::DrawScrollbar() {
    const float view = grid_.bottom - grid_.top;
    if (contentHeight_ > view) {
        const float thumb = std::max(32.0f, view * view / contentHeight_);
        const float top = grid_.top + (view - thumb) * scroll_ / (contentHeight_ - view);
        const float edge = grid_.right;
        Fill({edge - 11, top, edge - 6, top + thumb}, 2.5f, theme_.muted);
    }
}

void MainWindow::PaintRows() {
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row& row = rows_[i];
        const bool hot = hotRow_ == static_cast<int>(i);
        Fill(row.rect, 14, hot ? Mix(theme_.card, theme_.hover, 0.6f) : theme_.card);
        Outline(row.rect, 14, hot ? Fade(theme_.accent, 0.45f) : theme_.border, 1);
        float limit = row.rect.right - 16;
        for (const Control& c : controls_) {
            if (c.rect.top > row.rect.top && c.rect.bottom < row.textBottom && c.rect.left > row.rect.left &&
                c.rect.right < row.rect.right) {
                limit = std::min(limit, c.rect.left - 16);
            }
        }
        const float mid = (row.rect.top + row.textBottom) / 2;
        const D2D1_RECT_F tile{row.rect.left + 14, mid - 19, row.rect.left + 52, mid + 19};
        FillAccent(tile, 10, 0.22f);
        Text(row.icon, icon_.Get(), tile, theme_.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
        Text(row.title, body_.Get(), {row.rect.left + 68, row.rect.top + 12, limit, row.rect.top + 32}, theme_.text);
        const D2D1_RECT_F detail{row.rect.left + 68, row.rect.top + 33, limit, row.textBottom - 9};
        if (row.twoLines) {
            Wrapped(row.detail, small_.Get(), detail, theme_.muted);
        } else {
            Text(row.detail, small_.Get(), detail, theme_.muted);
        }
    }
    DrawSlider(Action::Power);
}

void MainWindow::PaintSettings() {
    Text(L"Settings", title_.Get(), {left_, 20, right_, 60}, theme_.text);
    target_->PushAxisAlignedClip(grid_, D2D1_ANTIALIAS_MODE_ALIASED);
    PaintRows();
    for (size_t i = 0; i < controls_.size(); ++i) {
        if (Scrolls(controls_[i])) DrawControl(i);
    }
    DrawScrollbar();
    target_->PopAxisAlignedClip();
}

// On the Settings page the big preview is out of view, so the sidebar shows a small one.
void MainWindow::PaintNowPlaying() {
    ID2D1Bitmap* bitmap = shown_.empty() ? nullptr : Bitmap(shown_);
    if (!bitmap || narrow_ || Size().height < 430) return;
    const float t = Ease(enter_), bottom = Size().height - 100;
    const D2D1_RECT_F picture{16, bottom - 128, kSidebar - 16, bottom - 128 + (kSidebar - 32) * 9 / 16};
    Shadow(picture, 12, 0.30f * t);
    Picture(bitmap, picture, 12, 1, t);
    Outline(picture, 12, D2D1::ColorF(0xFFFFFF, 0.18f * t), 1);
    brush_->SetColor(Fade(StatusColor(), t));
    target_->FillEllipse({{24, bottom - 18}, 4, 4}, brush_.Get());
    Text(app_.Status(), small_.Get(), {36, bottom - 28, kSidebar - 12, bottom - 8}, Fade(theme_.muted, t));
}

void MainWindow::Paint() {
    PAINTSTRUCT ps;
    BeginPaint(window_, &ps);
    ComPtr<ID2D1DeviceContext> frame;
    bool lost = false;
    if (BeginFrame(frame)) {
        const D2D1_SIZE_F size = Size();
        target_.Swap(frame);  // Everything drawn below goes to this frame.
        Move(0);
        PaintBackdrop();
        const float inset = narrow_ ? 14.0f : 18.0f;
        const D2D1_RECT_F logo{inset, 18, inset + 36, 54};
        if (logo_) target_->DrawBitmap(logo_.Get(), logo);
        if (!narrow_) {
            Text(L"Livescape", heading_.Get(), {64, 18, kSidebar - 8, 54}, theme_.text);
            Text(L"Version " APP_VERSION, small_.Get(), {26, size.height - 38, kSidebar - 8, size.height - 16},
                 theme_.muted);
        }

        // A new page slides up into place.
        Move(18 * (1 - Ease(enter_)));
        if (page_ == Page::Wallpapers) {
            PaintWallpapers();
        } else {
            PaintSettings();
        }
        for (size_t i = 0; i < controls_.size(); ++i) {
            const Control& c = controls_[i];
            if (!Scrolls(c) && c.look != Look::Nav && c.action != Action::Dismiss) DrawControl(i);
        }
        Move(0);
        if (!app_.Notice().empty()) {
            const D2D1_RECT_F bar = NoticeBar();
            Fill(bar, 8, app_.NoticeIsGood() ? theme_.good : theme_.notice);
            float limit = bar.right;
            for (const Control& c : controls_) {
                if (c.action == Action::Dismiss) limit = c.rect.left - 12;
            }
            Wrapped(app_.Notice(), body_.Get(), {bar.left + 16, bar.top, limit, bar.bottom}, theme_.text);
        }
        if (nav_ >= 0) {
            FillAccent({12, nav_, side_ - 12, nav_ + 40}, 10, 0.24f);
            Outline({12, nav_, side_ - 12, nav_ + 40}, 10, Fade(theme_.accent, 0.28f), 1);
            FillAccent({12, nav_ + 10, 16, nav_ + 30}, 2, 1);
        }
        if (page_ == Page::Settings) PaintNowPlaying();
        for (size_t i = 0; i < controls_.size(); ++i) {
            if (controls_[i].look == Look::Nav || controls_[i].action == Action::Dismiss) DrawControl(i);
        }
        target_.Swap(frame);
        frame.Reset();
        lost = !Ok(surface_->EndDraw(), L"EndDraw for the window") ||
               !Ok(composition_->Commit(), L"Commit for the window");
    } else {
        lost = target_ != nullptr && !IsIconic(window_);
    }
    if (lost) {  // The graphics driver was reset or updated. Make everything again.
        thumbnails_.clear();
        bitmaps_.clear();
        large_.clear();
        largeBitmaps_.clear();
        logo_.Reset();
        backdrop_.Reset();
        backdropBefore_.Reset();
        accent_.Reset();
        shade_.Reset();
        shadeUp_.Reset();
        spotlight_.Reset();
        brush_.Reset();
        surface_.Reset();
        visual_.Reset();
        root_.Reset();
        composition_.Reset();
        target_.Reset();
        if (++failures_ <= 5) SetTimer(window_, kRetry, 500, nullptr);
    } else {
        failures_ = 0;
    }
    EndPaint(window_, &ps);
}

// ---------------------------------------------------------------- screen readers

namespace {
constexpr int kTextIds = 1000000;  // Items that are only text, above every control's id.
}

std::vector<AccessibleItem> MainWindow::AccessibleItems() const {
    std::vector<AccessibleItem> items;
    const float scale = Dpi() / 96.0f;
    const auto place = [&](const D2D1_RECT_F& r) {
        RECT out{std::lround(r.left * scale), std::lround(r.top * scale), std::lround(r.right * scale),
                 std::lround(r.bottom * scale)};
        MapWindowPoints(window_, nullptr, reinterpret_cast<POINT*>(&out), 2);
        return out;
    };
    int textId = kTextIds;
    const auto text = [&](const std::wstring& name, const D2D1_RECT_F& r) {
        items.push_back({textId++, AccessibleItem::Kind::Text, name, place(r)});
    };
    if (!app_.Notice().empty()) {
        text(app_.Notice(), NoticeBar());
    }
    if (page_ == Page::Wallpapers) {
        const std::wstring current = Current();
        text(current.empty() ? app_.Status() : FileName(current) + L". " + app_.Status(), hero_);
    }
    for (size_t i = 0; i < controls_.size(); ++i) {
        const Control& c = controls_[i];
        AccessibleItem item;
        item.id = static_cast<int>(c.action) * 1000 + static_cast<int>(c.index);
        item.kind = c.look == Look::Toggle ? AccessibleItem::Kind::Toggle : AccessibleItem::Kind::Button;
        item.name = c.look == Look::Card     ? FileName(c.text)
                    : c.look == Look::Corner ? L"Remove " + FileName(c.text) + L" from the list"
                                             : c.text;
        for (const Row& row : rows_) {
            if (c.rect.top > row.rect.top && c.rect.bottom < row.rect.bottom && c.rect.left > row.rect.left &&
                c.rect.right < row.rect.right) {
                item.name = row.title + (c.text.empty() ? L"" : L": " + c.text) + L". " + row.detail;
            }
        }
        if (c.on && c.look == Look::Card) item.name += L", in use";
        if (c.on && (c.look == Look::Nav || c.look == Look::Segment)) item.name += L", selected";
        item.screen = place(c.rect);
        item.enabled = c.enabled;
        item.focused = focus_ == static_cast<int>(i);
        item.on = c.on;
        item.offscreen = Scrolls(c) && (c.rect.bottom <= grid_.top || c.rect.top >= grid_.bottom);
        items.push_back(std::move(item));
    }
    return items;
}

// Posted, because an action can open a dialog and the screen reader is waiting for an answer.
void MainWindow::AccessibleInvoke(int id) { PostMessageW(window_, kInvokeItem, static_cast<WPARAM>(id), 0); }

void MainWindow::AccessibleFocus(int id) {
    for (size_t i = 0; i < controls_.size(); ++i) {
        if (static_cast<int>(controls_[i].action) * 1000 + static_cast<int>(controls_[i].index) == id) {
            SetFocusTo(static_cast<int>(i));
            return;
        }
    }
}

// ---------------------------------------------------------------- input

int MainWindow::HitTest(LPARAM position) const {
    const float scale = 96.0f / Dpi();
    const float x = GET_X_LPARAM(position) * scale, y = GET_Y_LPARAM(position) * scale;
    for (size_t i = controls_.size(); i-- > 0;) {  // Backwards: a button on a card comes after the card.
        const Control& c = controls_[i];
        if (Scrolls(c) && !Contains(grid_, x, y)) continue;
        if (Contains(c.rect, x, y)) return static_cast<int>(i);
    }
    return -1;
}

void MainWindow::Invoke(size_t index) {
    if (index >= controls_.size() || !controls_[index].enabled) return;
    const Control c = controls_[index];  // Copied: actions rebuild the list.
    switch (c.action) {
        case Action::ShowWallpapers:
        case Action::ShowSettings:
            page_ = c.action == Action::ShowSettings ? Page::Settings : Page::Wallpapers;
            scroll_ = 0;
            hotRow_ = -1;
            enter_ = motion_ ? 0.0f : 1.0f;
            if (page_ == Page::Settings) {
                usage_.clear();
                usageTime_ = 0;
                UpdateUsage();
                SetTimer(window_, kUsage, 2000, nullptr);
            } else {
                KillTimer(window_, kUsage);
            }
            return Refresh();
        case Action::Pause: return app_.TogglePause();
        case Action::Remove: return app_.RemoveWallpaper();
        case Action::Hide: return app_.HideVideo(c.text);
        case Action::ShowHidden: return app_.ShowHidden();
        case Action::Fit: return app_.SetFit(static_cast<::Fit>(c.index));
        case Action::Target: return app_.SetTarget(c.index ? app_.Monitors()[c.index - 1].id : std::wstring{});
        case Action::Choose: return app_.ChooseVideo();
        case Action::OpenFolder: return app_.OpenFolder();
        case Action::ChangeFolder: return app_.ChooseFolder();
        case Action::Card: return app_.Apply(c.text);
        case Action::Startup: return app_.SetStartup(!c.on);
        case Action::Power: return app_.SetPower(static_cast<::Power>(c.index));
        case Action::Shortcut: return app_.SetShortcut(!c.on);
        case Action::Battery: return app_.SetPauseOnBattery(!c.on);
        case Action::PauseApps: {
            const float scale = Dpi() / 96.0f;
            POINT at{std::lround(c.rect.right * scale), std::lround((c.rect.bottom + 4) * scale)};
            ClientToScreen(window_, &at);
            return app_.ChoosePauseApps(window_, at);
        }
        case Action::Update: return app_.CheckUpdates();
        case Action::Dismiss: return app_.ClearNotice();
        case Action::Exit: PostMessageW(FindWindowW(kControllerClass, nullptr), WM_CLOSE, 0, 0); return;
    }
}

void MainWindow::MoveFocus(int step) {
    if (controls_.empty()) return;
    const int count = static_cast<int>(controls_.size());
    int next = focus_ < 0 ? (step > 0 ? -1 : count) : focus_;
    for (int i = 0; i < count; ++i) {
        next = (next + step + count) % count;
        if (controls_[next].enabled) break;
    }
    SetFocusTo(next);
}

void MainWindow::SetFocusTo(int index) {
    focus_ = index;
    showFocus_ = true;
    accessibility_.FocusMoved(static_cast<int>(controls_[index].action) * 1000 +
                              static_cast<int>(controls_[index].index));
    if (Scrolls(controls_[index])) {
        const D2D1_RECT_F r = controls_[index].rect;
        if (r.top < grid_.top + 4) ScrollTo(scroll_ - (grid_.top + 4 - r.top));
        if (r.bottom > grid_.bottom - 4) ScrollTo(scroll_ + r.bottom - grid_.bottom + 4);
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void MainWindow::ScrollTo(float offset) {
    scroll_ = offset;
    Refresh();
}

LRESULT MainWindow::OnMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_PAINT:
            Paint();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) Refresh();
            return 0;
        case WM_DPICHANGED: {
            const RECT& r = *reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            const int dpi = static_cast<int>(GetDpiForWindow(window_));
            reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {MulDiv(kMinWidth, dpi, 96),
                                                                     MulDiv(kMinHeight, dpi, 96)};
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE && loader_) {
                ScanFolder();
                app_.RetryMissing();
            }
            return 0;
        case WM_SETTINGCHANGE:
            if (lParam && wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0) {
                ApplyTheme();
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE: {
            if (!tracking_) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window_, 0};
                tracking_ = TrackMouseEvent(&track) != 0;
            }
            const int hot = HitTest(lParam);
            const float scale = 96.0f / Dpi();
            cursor_ = {GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale};
            int row = -1;
            for (size_t i = 0; i < rows_.size(); ++i) {
                if ((page_ == Page::Wallpapers || Contains(grid_, cursor_.x, cursor_.y)) &&
                    Contains(rows_[i].rect, cursor_.x, cursor_.y)) row = static_cast<int>(i);
            }
            if (row != hotRow_) {
                hotRow_ = row;
                InvalidateRect(window_, nullptr, FALSE);
            }
            if (hot != hot_ || (motion_ && page_ == Page::Wallpapers && (Contains(hero_, cursor_.x, cursor_.y) || spot_ > 0))) {
                hot_ = hot;
                StartAnimation();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking_ = false;
            hot_ = hotRow_ = -1;
            StartAnimation();
            return 0;
        case WM_LBUTTONDOWN:
            pressed_ = HitTest(lParam);
            showFocus_ = false;
            InvalidateRect(window_, nullptr, FALSE);
            return 0;
        case WM_LBUTTONUP: {
            const int released = HitTest(lParam);
            const bool click = released >= 0 && released == pressed_;
            pressed_ = -1;
            if (click) {
                focus_ = released;
                Invoke(static_cast<size_t>(released));
            }
            return 0;
        }
        case WM_MOUSEWHEEL:
            ScrollTo(scroll_ - GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA) * 90);
            return 0;
        case WM_KEYDOWN:
            switch (wParam) {
                case VK_TAB: MoveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0;
                case VK_RIGHT: case VK_DOWN: MoveFocus(1); return 0;
                case VK_LEFT: case VK_UP: MoveFocus(-1); return 0;
                case VK_RETURN: case VK_SPACE:
                    if (focus_ >= 0) Invoke(static_cast<size_t>(focus_));
                    return 0;
                case VK_F5: ScanFolder(); return 0;
                case VK_DELETE:  // On a card, the same as its button.
                    if (focus_ >= 0 && focus_ + 1 < static_cast<int>(controls_.size()) &&
                        controls_[focus_].look == Look::Card && controls_[focus_ + 1].look == Look::Corner) {
                        Invoke(static_cast<size_t>(focus_) + 1);
                    }
                    return 0;
            }
            break;
        case WM_TIMER:
            if (wParam == kAnimate) Animate();
            if (wParam == kRetry) {
                KillTimer(window_, kRetry);
                Refresh();
            }
            if (wParam == kUsage && !IsIconic(window_)) UpdateUsage();
            return 0;
        case WM_GETOBJECT:
            if (static_cast<long>(lParam) == UiaRootObjectId) return accessibility_.OnGetObject(wParam, lParam);
            break;
        case WM_DROPFILES:
            OnDrop(reinterpret_cast<HDROP>(wParam));
            return 0;
        case kInvokeItem:
            for (size_t i = 0; i < controls_.size(); ++i) {
                if (static_cast<WPARAM>(controls_[i].action) * 1000 + controls_[i].index == wParam) {
                    Invoke(i);
                    break;
                }
            }
            return 0;
        case kScanDone: {
            const std::unique_ptr<std::vector<std::wstring>> files(reinterpret_cast<std::vector<std::wstring>*>(lParam));
            if (wParam != scan_) return 0;
            // A video that was still being copied had no picture yet. Ask again.
            const size_t again = std::erase_if(thumbnails_, [&](const auto& entry) {
                return entry.second.tried && entry.second.pixels.empty() && !bitmaps_.contains(entry.first);
            });
            if (*files != files_ || again) {
                files_ = std::move(*files);
                Refresh();
            }
            return 0;
        }
        case kThumbnailReady:
            for (Thumbnail& thumb : loader_->Take()) {
                const std::wstring path = thumb.path;
                if (thumb.large) {
                    if (path == shown_ && !largeBitmaps_.contains(path)) large_[path] = std::move(thumb);
                    continue;
                }
                bitmaps_.erase(path);
                if (!thumb.pixels.empty()) moods_[path] = ReadMood(thumb.pixels, thumb.width, thumb.height);
                thumbnails_[path] = std::move(thumb);
            }
            SetMood();
            StartAnimation();
            return 0;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

LRESULT CALLBACK MainWindow::Proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        self->app_.OnMainWindowClosed();  // Deletes self.
        return 0;
    }
    return self->OnMessage(message, wParam, lParam);
}

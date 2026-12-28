#include "main_window.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

#include "app.h"
#include "log.h"
#include "resource.h"

namespace {

constexpr wchar_t kClass[] = APP_ID L".Window";
constexpr UINT kThumbnailReady = WM_APP + 20;
constexpr size_t kMaxFiles = 500;

// Sizes in device-independent pixels.
constexpr float kSidebar = 196;
constexpr float kPad = 24;
constexpr float kButton = 34;
constexpr float kGap = 8;
constexpr float kHero = 216;
constexpr float kCardGap = 16;
constexpr float kCardMin = 210;
constexpr float kLabel = 38;
constexpr float kRow = 72;
constexpr float kNotice = 44;
constexpr int kMinWidth = 900;
constexpr int kMinHeight = 600;

constexpr wchar_t kIconPictures[] = L"\uE8B9";
constexpr wchar_t kIconSettings[] = L"\uE713";
constexpr wchar_t kIconExit[] = L"\uE7E8";
constexpr wchar_t kIconPlay[] = L"\uE768";
constexpr wchar_t kIconPause[] = L"\uE769";
constexpr wchar_t kIconRemove[] = L"\uE74D";
constexpr wchar_t kIconAdd[] = L"\uE710";
constexpr wchar_t kIconFolder[] = L"\uE838";
constexpr wchar_t kIconUpdate[] = L"\uE895";
constexpr wchar_t kIconPower[] = L"\uE7E8";
constexpr wchar_t kIconBattery[] = L"\uE945";
constexpr wchar_t kIconApply[] = L"\uE73E";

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

bool Contains(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

}  // namespace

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
                            const wchar_t* font = L"Segoe UI") {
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
    BOOL fluent = FALSE;
    if (SUCCEEDED(dwrite_->GetSystemFontCollection(&fonts))) {
        fonts->FindFamilyName(L"Segoe Fluent Icons", &fontIndex, &fluent);
    }
    const wchar_t* icons = fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    if (!format(24, DWRITE_FONT_WEIGHT_SEMI_BOLD, title_) || !format(16, DWRITE_FONT_WEIGHT_SEMI_BOLD, heading_) ||
        !format(14, DWRITE_FONT_WEIGHT_NORMAL, body_) || !format(12, DWRITE_FONT_WEIGHT_NORMAL, small_) ||
        !format(16, DWRITE_FONT_WEIGHT_NORMAL, icon_, icons) || !format(26, DWRITE_FONT_WEIGHT_NORMAL, bigIcon_, icons)) {
        return false;
    }

    // Centred on the monitor the pointer is on, at that monitor's scale.
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    const RECT& work = mi.rcWork;
    if (!CreateWindowExW(0, kClass, L"LiteWallpaper", WS_OVERLAPPEDWINDOW, work.left, work.top, 100, 100, nullptr,
                         nullptr, app_.Instance(), this)) {
        Log(L"Creating the main window failed: %lu", GetLastError());
        return false;
    }
    const int dpi = static_cast<int>(GetDpiForWindow(window_));
    const int width = std::min(MulDiv(1120, dpi, 96), static_cast<int>(work.right - work.left));
    const int height = std::min(MulDiv(760, dpi, 96), static_cast<int>(work.bottom - work.top));
    SetWindowPos(window_, nullptr, (work.left + work.right - width) / 2, (work.top + work.bottom - height) / 2, width,
                 height, SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyTheme();
    loader_ = std::make_unique<ThumbnailLoader>(window_, kThumbnailReady);
    ScanFolder(true);
    return true;
}

void MainWindow::Activate() {
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
}

void MainWindow::Refresh() {
    LayOut();
    InvalidateRect(window_, nullptr, FALSE);
}

void MainWindow::ReloadFolder() {
    thumbnails_.clear();
    bitmaps_.clear();
    scroll_ = 0;
    ScanFolder(true);
}

void MainWindow::ApplyTheme() {
    const bool light = SystemUsesLightTheme();
    theme_ = light ? Theme{Rgb(0xFAFAFC), Rgb(0xF0F1F6), Rgb(0xFFFFFF), Rgb(0xECEDF4), Rgb(0xDDDFE8), Rgb(0x191A20),
                           Rgb(0x5B5F6E), Rgb(0x4C5BE0), Rgb(0x8A45D6), Rgb(0xFFFFFF), Rgb(0xFFF0D2)}
                   : Theme{Rgb(0x14151A), Rgb(0x1B1C23), Rgb(0x22242C), Rgb(0x2D3039), Rgb(0x353844), Rgb(0xF2F3F7),
                           Rgb(0xA0A5B5), Rgb(0x8E9BFF), Rgb(0xC48BFF), Rgb(0x11131C), Rgb(0x43351A)};
    const BOOL dark = !light;
    DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    const COLORREF caption = light ? RGB(0xF0, 0xF1, 0xF6) : RGB(0x1B, 0x1C, 0x23);
    DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    accent_.Reset();  // Made again in the new colors.
}

// Lists the folder when the window opens, or when it comes back to the front and the
// folder has changed. Nothing is scanned in the background.
void MainWindow::ScanFolder(bool force) {
    const std::wstring& folder = app_.Config().folder;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!folder.empty()) GetFileAttributesExW(folder.c_str(), GetFileExInfoStandard, &info);
    if (!force && CompareFileTime(&info.ftLastWriteTime, &folderTime_) == 0) return;
    folderTime_ = info.ftLastWriteTime;

    files_.clear();
    WIN32_FIND_DATAW found{};
    const std::wstring base = folder.ends_with(L'\\') ? folder : folder + L"\\";
    HANDLE search = folder.empty() ? INVALID_HANDLE_VALUE
                                   : FindFirstFileExW((base + L"*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) &&
                IsVideo(found.cFileName)) {
                files_.push_back(base + found.cFileName);
            }
        } while (files_.size() < kMaxFiles && FindNextFileW(search, &found));
        FindClose(search);
    }
    std::sort(files_.begin(), files_.end(), [](const std::wstring& a, const std::wstring& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(), -1,
                               b.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    Refresh();
}

D2D1_SIZE_F MainWindow::Size() const {
    RECT r{};
    GetClientRect(window_, &r);
    const float scale = 96.0f / GetDpiForWindow(window_);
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
    if (c.look == Look::Toggle) return 44;
    return (*c.icon ? (text > 0 ? text + 52 : 40) : text + 28);
}

void MainWindow::Add(Control c) { controls_.push_back(std::move(c)); }

// Places controls in a row that ends at `right`, keeping left-to-right order for Tab.
void MainWindow::AddRight(float right, float y, std::vector<Control> items) {
    float x = right + kGap;
    for (const Control& c : items) x -= ButtonWidth(c) + kGap;
    for (Control& c : items) {
        c.rect = {x, y, x + ButtonWidth(c), y + kButton};
        x = c.rect.right + kGap;
        Add(std::move(c));
    }
}

void MainWindow::AddRow(float y, const wchar_t* icon, std::wstring title, std::wstring detail) {
    rows_.push_back({{kSidebar + kPad, y, Size().width - kPad, y + kRow - 8}, icon, std::move(title),
                     std::move(detail)});
}

// The video shown for the current target, for the large preview.
std::wstring MainWindow::Current() const {
    for (const Monitor& m : app_.Monitors()) {
        if (!app_.Target().empty() && m.id != app_.Target()) continue;
        const std::wstring path = app_.Config().VideoFor(m.id);
        if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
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

    const auto nav = [&](Action action, float y, const wchar_t* text, const wchar_t* icon, bool on) {
        Add({action, Look::Nav, {12, y, kSidebar - 12, y + 40}, text, icon, 0, on});
    };
    nav(Action::ShowWallpapers, 72, L"My wallpapers", kIconPictures, page_ == Page::Wallpapers);
    nav(Action::ShowSettings, 116, L"Settings", kIconSettings, page_ == Page::Settings);
    nav(Action::Exit, size.height - 84, L"Exit app", kIconExit, false);

    if (page_ == Page::Wallpapers) {
        LayOutWallpapers();
    } else {
        LayOutSettings();
    }
    if (!app_.Problem().empty()) {
        AddRight(size.width - kPad - 6, size.height - kNotice - 7, {{Action::Dismiss, Look::Button, {}, L"Dismiss"}});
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
    const float left = kSidebar + kPad, right = size.width - kPad;
    hero_ = {left, 16, right, 16 + kHero};

    const std::wstring current = Current();
    if (app_.HasWallpaper()) {
        Control pause{Action::Pause, Look::Glass, {}, app_.UserPaused() ? L"Resume" : L"Pause",
                      app_.UserPaused() ? kIconPlay : kIconPause};
        Control remove{Action::Remove, Look::Glass, {}, L"Remove", kIconRemove};
        remove.enabled = !current.empty();
        const float y = hero_.bottom - 20 - kButton;
        pause.rect = {left + 24, y, left + 24 + ButtonWidth(pause), y + kButton};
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
    if (app_.Monitors().size() > 1) {
        std::vector<Control> targets{{Action::Target, Look::Segment, {}, L"All monitors", L"", 0,
                                      app_.Target().empty()}};
        for (size_t i = 0; i < app_.Monitors().size(); ++i) {
            const Monitor& m = app_.Monitors()[i];
            targets.push_back({Action::Target, Look::Segment, {}, m.name, L"", i + 1, app_.Target() == m.id});
        }
        AddRight(right - 24, hero_.top + 20, std::move(targets));
    }

    const float bar = hero_.bottom + 18;
    const bool noFolder = app_.Config().folder.empty();
    AddRight(right, bar, {{noFolder ? Action::ChangeFolder : Action::OpenFolder, Look::Button, {},
                           noFolder ? L"Select folder" : L"Open folder", kIconFolder},
                          {Action::Choose, Look::Primary, {}, L"Select wallpaper", kIconAdd}});
    grid_ = {kSidebar, bar + kButton + 10, size.width, size.height};
    if (!app_.Problem().empty()) grid_.bottom -= kNotice + 16;

    // Cards: videos in use from elsewhere first, then the folder.
    std::vector<std::wstring> all;
    for (const Monitor& m : app_.Monitors()) {
        const std::wstring path = app_.Config().VideoFor(m.id);
        const auto same = [&](const std::wstring& other) { return SamePath(other, path); };
        if (!path.empty() && std::none_of(files_.begin(), files_.end(), same) &&
            std::none_of(all.begin(), all.end(), same) && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            all.push_back(path);
        }
    }
    all.insert(all.end(), files_.begin(), files_.end());
    const float area = right - left;
    const int columns = std::max(1, static_cast<int>((area + kCardGap) / (kCardMin + kCardGap)));
    const float cardWidth = (area - kCardGap * (columns - 1)) / columns;
    const float cardHeight = cardWidth * 9 / 16 + kLabel;
    const int rows = (static_cast<int>(all.size()) + columns - 1) / columns;
    contentHeight_ = rows * (cardHeight + kCardGap) + 4;
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, contentHeight_ - (grid_.bottom - grid_.top)));
    bool missing = false;
    for (size_t i = 0; i < all.size(); ++i) {
        const float x = left + static_cast<int>(i % columns) * (cardWidth + kCardGap);
        const float y = grid_.top + 4 + static_cast<int>(i / columns) * (cardHeight + kCardGap) - scroll_;
        Add({Action::Card, Look::Card, {x, y, x + cardWidth, y + cardHeight}, all[i], L"", i, app_.IsActive(all[i])});
        missing |= !thumbnails_.contains(all[i]);
    }
    if (missing) {
        // Replaces the previous request, so ask again for anything it had not finished.
        std::vector<std::wstring> queue;
        for (const auto& path : all) {
            thumbnails_[path].path = path;
            if (thumbnails_[path].pixels.empty() && !bitmaps_.contains(path)) queue.push_back(path);
        }
        loader_->Load(std::move(queue));
    }
}

void MainWindow::LayOutSettings() {
    const float right = Size().width - kPad - 16;
    float y = 80;
    const auto row = [&](const wchar_t* icon, const wchar_t* title, std::wstring detail, std::vector<Control> items) {
        AddRow(y, icon, title, std::move(detail));
        AddRight(right, y + (kRow - 8 - kButton) / 2, std::move(items));
        y += kRow;
    };
    row(kIconPower, L"Start with Windows", L"Bring your wallpaper back when you sign in",
        {{Action::Startup, Look::Toggle, {}, L"", L"", 0, StartsWithWindows()}});
    row(kIconBattery, L"Pause on battery", L"Stop the video while your PC is unplugged",
        {{Action::Battery, Look::Toggle, {}, L"", L"", 0, app_.Config().pauseOnBattery}});
    if (app_.Config().folder.empty()) {
        row(kIconFolder, L"Wallpaper folder", L"No folder selected",
            {{Action::ChangeFolder, Look::Button, {}, L"Select folder"}});
    } else {
        row(kIconFolder, L"Wallpaper folder", app_.Config().folder,
            {{Action::OpenFolder, Look::Button, {}, L"Open"},
             {Action::ChangeFolder, Look::Button, {}, L"Change\u2026"}});
    }
    Control update{Action::Update, Look::Primary, {}, app_.UpdateBusy() ? L"Working\u2026" : L"Check for updates"};
    update.enabled = !app_.UpdateBusy();
    row(kIconUpdate, L"Updates", L"You have version " APP_VERSION L". The app only goes online when you click this.",
        {update});
}

// ---------------------------------------------------------------- drawing

bool MainWindow::CreateTarget() {
    if (target_ && accent_) return true;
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
               gradient(D2D1::ColorF(0x07080C, 0.88f), D2D1::ColorF(0x07080C, 0.10f), shade_);
    };
    // The app icon, at the exact pixel size it is drawn.
    const auto logo = [&] {
        const int pixels = MulDiv(30, static_cast<int>(GetDpiForWindow(window_)), 96);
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
    if (target_) return brushes();
    RECT r{};
    GetClientRect(window_, &r);
    const float dpi = static_cast<float>(GetDpiForWindow(window_));
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), dpi, dpi);
    const bool ok = Ok(d2d_->CreateHwndRenderTarget(properties,
                                           D2D1::HwndRenderTargetProperties(
                                               window_, D2D1::SizeU(std::max(1L, r.right), std::max(1L, r.bottom))),
                                           &target_),
              L"CreateHwndRenderTarget") &&
           Ok(target_->CreateSolidColorBrush(theme_.text, &brush_), L"CreateSolidColorBrush") &&
                    brushes();
    if (ok) logo();
    return ok;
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

ID2D1Bitmap* MainWindow::Bitmap(const std::wstring& path) {
    const auto done = bitmaps_.find(path);
    if (done != bitmaps_.end()) return done->second.Get();
    const auto it = thumbnails_.find(path);
    if (it == thumbnails_.end() || it->second.pixels.empty()) return nullptr;
    Thumbnail& t = it->second;
    ComPtr<ID2D1Bitmap> bitmap;
    target_->CreateBitmap({t.width, t.height}, t.pixels.data(), t.width * 4,
                          D2D1::BitmapProperties(
                              D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                          &bitmap);
    std::vector<BYTE>().swap(t.pixels);  // The GPU has it now.
    return (bitmaps_[path] = bitmap).Get();
}

// Fills a rounded rectangle with the centre of the picture, cropped to its shape.
void MainWindow::Picture(ID2D1Bitmap* bitmap, const D2D1_RECT_F& r, float radius) {
    ComPtr<ID2D1BitmapBrush> brush;
    if (FAILED(target_->CreateBitmapBrush(bitmap, &brush))) return;
    const D2D1_SIZE_F s = bitmap->GetSize();
    const float w = r.right - r.left, h = r.bottom - r.top, scale = std::max(w / s.width, h / s.height);
    brush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    brush->SetTransform(D2D1::Matrix3x2F(scale, 0, 0, scale, r.left + (w - s.width * scale) / 2,
                                         r.top + (h - s.height * scale) / 2));
    target_->FillRoundedRectangle({r, radius, radius}, brush.Get());
}

void MainWindow::FillAccent(const D2D1_RECT_F& r, float radius, float opacity) {
    accent_->SetStartPoint({r.left, r.top});
    accent_->SetEndPoint({r.right, r.bottom});
    accent_->SetOpacity(opacity);
    target_->FillRoundedRectangle({r, radius, radius}, accent_.Get());
}

void MainWindow::DrawCard(const Control& c, bool hot) {
    Fill(c.rect, 10, hot ? theme_.hover : theme_.card);
    const D2D1_RECT_F picture{c.rect.left + 5, c.rect.top + 5, c.rect.right - 5, c.rect.bottom - kLabel};
    if (ID2D1Bitmap* bitmap = Bitmap(c.text)) {
        Picture(bitmap, picture, 7);
    } else {
        Fill(picture, 7, theme_.window);
        Text(kIconPictures, bigIcon_.Get(), picture, theme_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (hot && !c.on) {
        const D2D1_POINT_2F mid{(picture.left + picture.right) / 2, (picture.top + picture.bottom) / 2};
        brush_->SetColor(D2D1::ColorF(0x07080C, 0.65f));
        target_->FillEllipse({mid, 24, 24}, brush_.Get());
        Text(kIconApply, icon_.Get(), {mid.x - 24, mid.y - 24, mid.x + 24, mid.y + 24}, Rgb(0xFFFFFF),
             DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    D2D1_RECT_F label{c.rect.left + 14, picture.bottom, c.rect.right - 12, c.rect.bottom};
    if (c.on) {
        const std::wstring badge = L"In use";
        const float w = Measure(badge, small_.Get()) + 18;
        const D2D1_RECT_F pill{label.right - w, label.top + 9, label.right, label.bottom - 8};
        FillAccent(pill, 10, 1);
        Text(badge, small_.Get(), pill, theme_.onAccent, DWRITE_TEXT_ALIGNMENT_CENTER);
        label.right = pill.left - 8;
    }
    Text(FileName(c.text), body_.Get(), label, theme_.text);
    Outline(c.rect, 10, c.on ? theme_.accent : theme_.border, c.on ? 2.0f : 1.0f);
}

void MainWindow::DrawControl(size_t index) {
    const Control& c = controls_[index];
    const bool hot = hot_ == static_cast<int>(index) && c.enabled;
    const float mid = (c.rect.top + c.rect.bottom) / 2;
    D2D1_COLOR_F color = theme_.text;
    switch (c.look) {
        case Look::Card:
            DrawCard(c, hot);
            break;
        case Look::Nav:
            if (c.on || hot) Fill(c.rect, 7, theme_.hover);
            if (c.on) FillAccent({c.rect.left, mid - 9, c.rect.left + 3, mid + 9}, 1.5f, 1);
            Text(c.icon, icon_.Get(), {c.rect.left + 14, c.rect.top, c.rect.left + 38, c.rect.bottom},
                 c.on ? theme_.accent : theme_.muted);
            Text(c.text, body_.Get(), {c.rect.left + 44, c.rect.top, c.rect.right - 8, c.rect.bottom}, theme_.text);
            break;
        case Look::Toggle: {
            const D2D1_RECT_F track{c.rect.right - 44, mid - 11, c.rect.right, mid + 11};
            if (c.on) {
                FillAccent(track, 11, hot ? 0.88f : 1.0f);
            } else {
                Fill(track, 11, hot ? theme_.hover : theme_.window);
                Outline(track, 11, theme_.muted, 1);
            }
            brush_->SetColor(c.on ? theme_.onAccent : theme_.muted);
            target_->FillEllipse({{c.on ? track.right - 11 : track.left + 11, mid}, 7, 7}, brush_.Get());
            break;
        }
        default: {
            const bool accent = c.look == Look::Primary || (c.look == Look::Segment && c.on);
            // These sit on top of the preview picture, so they do not follow the theme.
            const bool overlay = c.look == Look::Glass || c.look == Look::Segment;
            if (accent) {
                FillAccent(c.rect, 7, !c.enabled ? 0.4f : hot ? 0.86f : 1.0f);
                color = theme_.onAccent;
            } else if (overlay) {
                Fill(c.rect, 7, D2D1::ColorF(hot ? 0x3A3D4A : 0x1C1E26, 0.82f));
                Outline(c.rect, 7, D2D1::ColorF(0xFFFFFF, 0.22f), 1);
                color = Rgb(0xFFFFFF);
            } else {
                Fill(c.rect, 7, hot ? theme_.hover : theme_.card);
                Outline(c.rect, 7, theme_.border, 1);
            }
            if (!c.enabled && !accent) color.a = 0.4f;
            D2D1_RECT_F label = c.rect;
            if (*c.icon) {
                Text(c.icon, icon_.Get(), {c.rect.left + 13, c.rect.top, c.rect.left + 31, c.rect.bottom}, color);
                label.left += 38;
            }
            Text(c.text, body_.Get(), label, color,
                 *c.icon ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    if (showFocus_ && focus_ == static_cast<int>(index)) {
        Outline({c.rect.left - 3, c.rect.top - 3, c.rect.right + 3, c.rect.bottom + 3}, 10, theme_.text, 2);
    }
}

void MainWindow::PaintHero() {
    const std::wstring current = Current();
    const bool active = app_.HasWallpaper() && !current.empty();
    const float left = hero_.left + 24;
    ID2D1Bitmap* bitmap = active ? Bitmap(current) : nullptr;
    if (bitmap) {
        Picture(bitmap, hero_, 12);
    } else {
        FillAccent(hero_, 12, 1);
    }
    // Darkened from the left so white text is readable on any picture.
    shade_->SetStartPoint({hero_.left, 0});
    shade_->SetEndPoint({hero_.right, 0});
    target_->FillRoundedRectangle({hero_, 12, 12}, shade_.Get());

    const float textRight = hero_.right - 24;
    if (active) {
        const std::wstring name = FileName(current);
        Text(name.substr(0, name.find_last_of(L'.')), title_.Get(), {left, hero_.top + 62, textRight, hero_.top + 98},
             Rgb(0xFFFFFF));
        Text(app_.Status(), body_.Get(), {left, hero_.top + 98, textRight, hero_.top + 122}, Rgb(0xD5D8E3));
    } else {
        Text(L"Select live wallpaper", title_.Get(), {left, hero_.top + 72, textRight, hero_.top + 108},
             Rgb(0xFFFFFF));
        Text(L"Your Windows wallpaper is showing until you select one.", body_.Get(),
             {left, hero_.top + 110, textRight, hero_.top + 134}, Rgb(0xD5D8E3));
    }
}

void MainWindow::PaintWallpapers() {
    PaintHero();
    const float left = kSidebar + kPad, right = Size().width - kPad;
    size_t count = 0;
    float limit = right;
    for (const Control& c : controls_) {
        count += c.look == Look::Card;
        if (c.action == Action::OpenFolder || c.action == Action::ChangeFolder) limit = c.rect.left - 16;
    }
    const float bar = hero_.bottom + 18;
    Text(L"My wallpapers", heading_.Get(), {left, bar, limit, bar + 18}, theme_.text);
    Text(count == 1 ? L"1 wallpaper" : std::to_wstring(count) + L" wallpapers", small_.Get(),
         {left, bar + 19, limit, bar + 36}, theme_.muted);

    // Cards scroll, so they are clipped to their area.
    target_->PushAxisAlignedClip(grid_, D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t i = 0; i < controls_.size(); ++i) {
        const Control& c = controls_[i];
        if (c.look == Look::Card && c.rect.bottom >= grid_.top && c.rect.top <= grid_.bottom) DrawControl(i);
    }
    const float view = grid_.bottom - grid_.top;
    if (count == 0) {
        const float mid = (grid_.top + grid_.bottom) / 2;
        Text(kIconPictures, bigIcon_.Get(), {left, mid - 66, right, mid - 30}, theme_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        Text(L"No wallpapers here yet", heading_.Get(), {left, mid - 24, right, mid}, theme_.text,
             DWRITE_TEXT_ALIGNMENT_CENTER);
        Text(app_.Config().folder.empty() ? L"Select a wallpaper, or select a folder that has your MP4 files."
                                          : L"Select a wallpaper, or put MP4 files in your folder.",
             body_.Get(), {left, mid + 2, right, mid + 26},
             theme_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (contentHeight_ > view) {
        const float thumb = std::max(32.0f, view * view / contentHeight_);
        const float top = grid_.top + (view - thumb) * scroll_ / (contentHeight_ - view);
        const float edge = Size().width;
        Fill({edge - 11, top, edge - 6, top + thumb}, 2.5f, theme_.muted);
    }
    target_->PopAxisAlignedClip();
}

void MainWindow::PaintSettings() {
    Text(L"Settings", title_.Get(), {kSidebar + kPad, 20, Size().width - kPad, 60}, theme_.text);
    for (const Row& row : rows_) {
        Fill(row.rect, 10, theme_.card);
        Outline(row.rect, 10, theme_.border, 1);
        float limit = row.rect.right - 16;
        for (const Control& c : controls_) {
            if (c.rect.top > row.rect.top && c.rect.bottom < row.rect.bottom && c.rect.left > row.rect.left) {
                limit = std::min(limit, c.rect.left - 16);
            }
        }
        Text(row.icon, icon_.Get(), {row.rect.left + 20, row.rect.top, row.rect.left + 44, row.rect.bottom},
             theme_.accent);
        Text(row.title, body_.Get(), {row.rect.left + 56, row.rect.top + 12, limit, row.rect.top + 32}, theme_.text);
        Text(row.detail, small_.Get(), {row.rect.left + 56, row.rect.top + 33, limit, row.rect.top + 51},
             theme_.muted);
    }
}

void MainWindow::Paint() {
    PAINTSTRUCT ps;
    BeginPaint(window_, &ps);
    if (CreateTarget()) {
        const D2D1_SIZE_F size = Size();
        target_->BeginDraw();
        target_->Clear(theme_.window);
        brush_->SetColor(theme_.sidebar);
        target_->FillRectangle({0, 0, kSidebar, size.height}, brush_.Get());

        const D2D1_RECT_F logo{20, 20, 50, 50};
        if (logo_) target_->DrawBitmap(logo_.Get(), logo);
        Text(L"LiteWallpaper", heading_.Get(), {60, 20, kSidebar - 8, 50}, theme_.text);
        Text(L"Version " APP_VERSION, small_.Get(), {26, size.height - 38, kSidebar - 8, size.height - 16},
             theme_.muted);

        if (page_ == Page::Wallpapers) {
            PaintWallpapers();
        } else {
            PaintSettings();
        }
        if (!app_.Problem().empty()) {
            const D2D1_RECT_F bar{kSidebar + kPad, size.height - kNotice - 12, size.width - kPad, size.height - 12};
            Fill(bar, 8, theme_.notice);
            float limit = bar.right;
            for (const Control& c : controls_) {
                if (c.action == Action::Dismiss) limit = c.rect.left - 12;
            }
            Text(app_.Problem(), body_.Get(), {bar.left + 16, bar.top, limit, bar.bottom}, theme_.text);
        }
        for (size_t i = 0; i < controls_.size(); ++i) {
            if (controls_[i].look != Look::Card) DrawControl(i);
        }
        if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
            thumbnails_.clear();
            bitmaps_.clear();
            logo_.Reset();
            accent_.Reset();
            shade_.Reset();
            brush_.Reset();
            target_.Reset();
            Refresh();
        }
    }
    EndPaint(window_, &ps);
}

// ---------------------------------------------------------------- input

int MainWindow::HitTest(LPARAM position) const {
    const float scale = 96.0f / GetDpiForWindow(window_);
    const float x = GET_X_LPARAM(position) * scale, y = GET_Y_LPARAM(position) * scale;
    for (size_t i = 0; i < controls_.size(); ++i) {
        const Control& c = controls_[i];
        if (c.look == Look::Card && !Contains(grid_, x, y)) continue;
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
            return Refresh();
        case Action::Pause: return app_.TogglePause();
        case Action::Remove: return app_.RemoveWallpaper();
        case Action::Fit: return app_.SetFit(static_cast<::Fit>(c.index));
        case Action::Target: return app_.SetTarget(c.index ? app_.Monitors()[c.index - 1].id : std::wstring{});
        case Action::Choose: return app_.ChooseVideo();
        case Action::OpenFolder: return app_.OpenFolder();
        case Action::ChangeFolder: return app_.ChooseFolder();
        case Action::Card: return app_.Apply(c.text);
        case Action::Startup: return app_.SetStartup(!c.on);
        case Action::Battery: return app_.SetPauseOnBattery(!c.on);
        case Action::Update: return app_.CheckUpdates();
        case Action::Dismiss: return app_.ClearProblem();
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
    focus_ = next;
    showFocus_ = true;
    if (controls_[next].look == Look::Card) {
        const D2D1_RECT_F r = controls_[next].rect;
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
            if (target_) target_->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
            if (wParam != SIZE_MINIMIZED) Refresh();
            return 0;
        case WM_DPICHANGED: {
            const RECT& r = *reinterpret_cast<const RECT*>(lParam);
            if (target_) target_->SetDpi(LOWORD(wParam), LOWORD(wParam));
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
            if (LOWORD(wParam) != WA_INACTIVE && loader_) ScanFolder(false);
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
            if (hot != hot_) {
                hot_ = hot;
                InvalidateRect(window_, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking_ = false;
            hot_ = -1;
            InvalidateRect(window_, nullptr, FALSE);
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
            if (page_ == Page::Wallpapers) ScrollTo(scroll_ - GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA) * 90);
            return 0;
        case WM_KEYDOWN:
            switch (wParam) {
                case VK_TAB: MoveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0;
                case VK_RIGHT: case VK_DOWN: MoveFocus(1); return 0;
                case VK_LEFT: case VK_UP: MoveFocus(-1); return 0;
                case VK_RETURN: case VK_SPACE:
                    if (focus_ >= 0) Invoke(static_cast<size_t>(focus_));
                    return 0;
                case VK_F5: ScanFolder(true); return 0;
            }
            break;
        case kThumbnailReady:
            for (Thumbnail& thumb : loader_->Take()) {
                const std::wstring path = thumb.path;
                bitmaps_.erase(path);
                thumbnails_[path] = std::move(thumb);
            }
            InvalidateRect(window_, nullptr, FALSE);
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

#pragma once
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>
#include <shellapi.h>

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "accessibility.h"
#include "mood.h"
#include "thumbnails.h"
#include "util.h"

class App;

// The "My wallpapers" window. It is drawn with Direct2D only when something changes,
// and everything it uses is freed when it closes.
class MainWindow final : public AccessibleHost {
public:
    explicit MainWindow(App& app) : app_(app) {}
    ~MainWindow();
    bool Create();
    void Activate();
    void Refresh();  // Redraws after a change in App.
    void ReloadFolder();
    HWND Handle() const { return window_; }
    void Announce(const std::wstring& text) { accessibility_.Announce(text); }

    HWND AccessibleWindow() const override { return window_; }
    std::vector<AccessibleItem> AccessibleItems() const override;
    void AccessibleInvoke(int id) override;
    void AccessibleFocus(int id) override;

private:
    enum class Action {
        ShowWallpapers, ShowSettings, Exit, Pause, Remove, Fit, Target, Choose, OpenFolder, ChangeFolder, Card,
        Startup, Power, Battery, Shortcut, PauseApps, Update, Dismiss, Hide, ShowHidden,
    };
    enum class Look { Nav, Button, Primary, Glass, Segment, Toggle, Card, Corner, Tile };  // Corner: the button on a card.
    enum class Page { Wallpapers, Settings };
    static bool InGrid(Look look) { return look == Look::Card || look == Look::Corner || look == Look::Tile; }
    struct Control {
        Action action;
        Look look;
        D2D1_RECT_F rect;
        std::wstring text;
        const wchar_t* icon = L"";  // Segoe Fluent Icons
        size_t index = 0;
        bool on = false;
        bool enabled = true;
    };
    // Cards, and everything in Settings, move with the scroll position and are clipped to grid_.
    bool Scrolls(const Control& c) const {
        return InGrid(c.look) || (page_ == Page::Settings && c.look != Look::Nav && c.action != Action::Dismiss);
    }
    struct Theme {
        D2D1_COLOR_F window, sidebar, card, hover, border, text, muted, accent, accent2, onAccent, notice, good;
    };

    static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT OnMessage(UINT, WPARAM, LPARAM);

    void ApplyTheme();
    bool CreateTarget();
    bool CreateDevices();
    bool BeginFrame(ComPtr<ID2D1DeviceContext>& frame);
    void Move(float down);
    void ScanFolder();
    void OnDrop(HDROP drop);
    void SetFocusTo(int index);
    void LayOut();
    void LayOutWallpapers();
    void LayOutSettings();
    void Add(Control control);
    float ButtonWidth(const Control& control) const;
    void AddRight(float right, float y, std::vector<Control> items);
    float AddRow(float y, const wchar_t* icon, std::wstring title, std::wstring detail, std::vector<Control> items);
    float StartupRow(float y);
    float AppsRow(float y);
    float PowerRow(float y);
    void PaintRows();
    D2D1_COLOR_F StatusColor() const;
    void DrawScrollbar();
    float NoticeHeight() const;
    D2D1_RECT_F NoticeBar() const;
    void Paint();
    void PaintWallpapers();
    void PaintSettings();
    void PaintHero();
    void PaintNowPlaying();
    void Shadow(const D2D1_RECT_F& rect, float radius, float strength);
    float Chip(float x, float y, const std::wstring& text, const D2D1_COLOR_F* dot = nullptr);
    void UpdateUsage();
    ID2D1Bitmap* Bitmap(const std::wstring& path);
    ID2D1Bitmap* Preview(const std::wstring& path);
    ComPtr<ID2D1Bitmap> Upload(Thumbnail& thumbnail);
    void Picture(ID2D1Bitmap* bitmap, const D2D1_RECT_F& rect, float radius, float zoom = 1, float opacity = 1,
                 D2D1_POINT_2F shift = {});
    void Shade(ID2D1LinearGradientBrush* brush, D2D1_POINT_2F from, D2D1_POINT_2F to, const D2D1_RECT_F& rect,
               float radius);
    void Glow(const D2D1_RECT_F& rect, float radius, float strength);
    void DrawSlider(Action action);
    void PaintBackdrop();
    void PaintOrbs();
    void SetMood();
    float Lit(size_t index) const;
    void StartAnimation();
    void Animate();
    void FillAccent(const D2D1_RECT_F& rect, float radius, float opacity);
    std::wstring Current() const;
    void DrawControl(size_t index);
    void DrawCard(const Control& control, float lit);
    void Text(const std::wstring& text, IDWriteTextFormat* format, D2D1_RECT_F rect, const D2D1_COLOR_F& color,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);
    void Wrapped(const std::wstring& text, IDWriteTextFormat* format, D2D1_RECT_F rect, const D2D1_COLOR_F& color,
                 DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);
    float Measure(const std::wstring& text, IDWriteTextFormat* format) const;
    void Fill(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void Outline(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width);
    int HitTest(LPARAM position) const;
    void Invoke(size_t index);
    void MoveFocus(int step);
    void ScrollTo(float offset);
    float Dpi() const;
    D2D1_SIZE_F Size() const;

    App& app_;
    HWND window_ = nullptr;
    Theme theme_{};
    ComPtr<ID2D1Factory1> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    // Draws into a DirectComposition surface. A swap chain would let game overlays draw their
    // panels into the window.
    ComPtr<ID2D1DeviceContext> target_;
    ComPtr<IDCompositionDesktopDevice> composition_;
    ComPtr<IDCompositionTarget> root_;
    ComPtr<IDCompositionVisual2> visual_;
    ComPtr<IDCompositionSurface> surface_;
    SIZE surfaceSize_{};
    int failures_ = 0;        // In a row. Stops trying after a few.
    D2D1_POINT_2F origin_{};  // Where the window starts in the surface's texture.
    ComPtr<ID2D1StrokeStyle> dashes_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1LinearGradientBrush> accent_, shade_, shadeUp_;
    ComPtr<ID2D1RadialGradientBrush> spotlight_;
    ComPtr<ID2D1Bitmap> logo_;
    ComPtr<IDWriteTextFormat> title_, display_, heading_, body_, small_, icon_, bigIcon_;

    std::unique_ptr<ThumbnailLoader> loader_;
    std::map<std::wstring, Thumbnail> thumbnails_;  // No pixels: tried, but there is no picture.
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> bitmaps_;
    std::map<std::wstring, Thumbnail> large_;  // Only for the preview: the current and the previous one.
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> largeBitmaps_;
    std::map<std::wstring, Mood> moods_;
    std::vector<std::wstring> files_;
    unsigned scan_ = 0;  // Number of the newest scan; results of older ones are ignored.
    Accessibility accessibility_{*this};

    struct Row {
        D2D1_RECT_F rect;
        const wchar_t* icon;
        std::wstring title, detail;
        float textBottom;  // Buttons can be below the text.
        bool twoLines;
    };
    Page page_ = Page::Wallpapers;
    std::vector<Control> controls_;
    std::vector<Row> rows_;
    bool narrow_ = false;          // The sidebar shows only icons.
    bool wide_ = false;            // The wallpapers are in a panel beside the preview.
    D2D1_RECT_F panel_{};
    D2D1_RECT_F cards_{};          // Heading, buttons and cards.
    float side_ = 0;               // Its width.
    float left_ = 0, right_ = 0;   // Edges of the page, centred in a wide window.
    float chipLimit_ = 0;          // Where the labels on the preview have to end.
    float logoDpi_ = 0;
    D2D1_RECT_F hero_{};
    D2D1_RECT_F grid_{};
    float contentHeight_ = 0;
    float scroll_ = 0;
    int hot_ = -1;
    int pressed_ = -1;
    int focus_ = -1;
    bool showFocus_ = false;
    bool tracking_ = false;

    // Animation. A timer runs only while something is moving.
    struct Slider {
        size_t selected = 0;
        D2D1_RECT_F rect{};
    };
    std::map<int, float> lit_;      // Hover strength per control, 0 to 1.
    std::map<int, float> switched_;  // Position of each toggle, 0 to 1.
    std::map<Action, Slider> sliders_;
    std::wstring shown_, previous_;  // Pictures the preview fades between.
    float fade_ = 1;
    float nav_ = -1;           // Top of the highlight that slides between the pages.
    int hotRow_ = -1;          // The setting under the pointer.
    float enter_ = 1;  // Progress of the page sliding in.
    bool animating_ = false;
    bool motion_ = true;
    LONGLONG lastFrame_ = 0;
    D2D1_POINT_2F cursor_{};    // Pointer position in the window.
    D2D1_POINT_2F pan_{};       // The preview leans a little towards the pointer, -1 to 1.
    float spot_ = 0;            // Strength of the light under the pointer.
    std::wstring usage_;        // CPU and RAM of this app, while Settings is open.
    ULONGLONG usageCpu_ = 0, usageTime_ = 0;
    float ambience_ = 0;
    ComPtr<ID2D1Bitmap> backdrop_, backdropBefore_;
};

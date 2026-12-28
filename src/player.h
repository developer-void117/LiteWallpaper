#pragma once
#include <d3d11_4.h>
#include <dcomp.h>
#include <mfapi.h>
#include <mfidl.h>

#include <mutex>
#include <string>
#include <thread>

#include "util.h"

// The D3D11 device, Media Foundation and DirectComposition objects shared by all
// players. Only created while there is a video to show.
class VideoSystem {
public:
    ~VideoSystem() { Stop(); }
    bool Start(HWND controller);
    void Stop();
    bool Running() const { return started_; }

    HWND controller = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionSurface> black;  // One pixel, stretched behind letterboxed video.

private:
    bool Create();
    bool started_ = false;
    HANDLE lostEvent_ = nullptr;
    HANDLE lostWait_ = nullptr;
    DWORD lostCookie_ = 0;
};

// One looping video. Its thread sleeps until a frame is due, then the graphics card
// scales the next one into a DirectComposition surface. Frames stay on the graphics card,
// and nothing runs while it is paused. There is no swap chain on purpose: game overlays
// hook those and would draw their panels into the wallpaper, underneath the icons.
class Player {
public:
    enum class State { Loading, Ready, Failed };

    // Plays `source`, which is `path` itself or a smaller copy of it, at no more than the
    // size needed to fill `screen`.
    Player(VideoSystem& system, std::wstring path, std::wstring source, SIZE screen, WPARAM id);
    ~Player();

    // Handles WM_APP_PLAYER. Returns true if the state changed.
    bool OnEvent();
    void SetPlaying(bool playing);

    const std::wstring path;
    const std::wstring source;
    const SIZE screen;
    const WPARAM id;

    // Valid once Ready.
    State state = State::Loading;
    std::wstring error;
    SIZE size{};         // Size of the video.
    SIZE output{};       // Size it is drawn at.
    double rate = 0;     // Frames per second.
    ComPtr<IUnknown> surface;

private:
    struct Shared {      // Written by the thread before it posts, read by OnEvent.
        State state = State::Loading;
        std::wstring error;
        SIZE size{}, output{};
        double rate = 0;
        ComPtr<IUnknown> surface;
    };
    class Renderer;
    void Run(ID3D11Device* device, IMFDXGIDeviceManager* manager, IDCompositionDevice* composition);
    void Report(State state, std::wstring error);

    const HWND controller_;
    std::mutex mutex_;   // Guards shared_, wanted_ and stop_.
    Shared shared_;
    bool wanted_ = false;
    bool stop_ = false;
    UniqueHandle wake_;
    std::thread thread_;
    bool playing_ = false;
};

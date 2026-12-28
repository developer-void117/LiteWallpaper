#pragma once
#include <d3d11_4.h>
#include <dcomp.h>
#include <mfapi.h>
#include <mfmediaengine.h>

#include <atomic>
#include <string>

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
    ComPtr<IMFMediaEngineClassFactory> factory;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionSurface> black;  // One pixel, stretched behind letterboxed video.

private:
    bool Create();
    bool started_ = false;
    HANDLE lostEvent_ = nullptr;
    HANDLE lostWait_ = nullptr;
    DWORD lostCookie_ = 0;
};

// One decoded video. Media Foundation presents each new frame straight into a
// swap chain that DWM composes, so this process does not wake up per frame.
class Player {
public:
    enum class State { Loading, Ready, Failed };

    static std::unique_ptr<Player> Create(VideoSystem& system, const std::wstring& path, WPARAM id);
    ~Player();

    // Handles an event posted to the controller. Returns true if state or surface changed.
    bool OnEvent(DWORD event);
    void SetPlaying(bool playing);
    // Never decode into a surface larger than any monitor needs.
    void LimitOutput(float scale);

    const std::wstring path;
    const WPARAM id;
    State state = State::Loading;
    std::wstring error;
    SIZE size{};      // Display size of the video.
    SIZE output{};    // Size of the swap chain.
    ComPtr<IUnknown> surface;

private:
    class Notify;
    Player(VideoSystem& system, std::wstring p, WPARAM i);
    void Fail(std::wstring message);
    void DropAudio();
    bool RefreshSurface();

    VideoSystem& system_;
    ComPtr<Notify> notify_;
    ComPtr<IMFMediaEngineEx> engine_;
    bool playing_ = false;
};

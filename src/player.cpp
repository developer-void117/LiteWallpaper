#include "player.h"

#include <d3d10.h>
#include <mferror.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>

#include "log.h"

bool VideoSystem::Start(HWND target) {
    if (started_) return true;
    controller = target;
    if (!Ok(MFStartup(MF_VERSION, MFSTARTUP_LITE), L"MFStartup")) return false;
    started_ = true;
    if (Create()) return true;
    Stop();
    return false;
}

bool VideoSystem::Create() {
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (!Ok(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                              &device, nullptr, nullptr),
            L"D3D11CreateDevice")) {
        return false;
    }
    // Media Foundation uses the device from its own threads.
    ComPtr<ID3D10Multithread> multithread;
    if (!Ok(device.As(&multithread), L"ID3D10Multithread")) return false;
    multithread->SetMultithreadProtected(TRUE);

    UINT token = 0;
    if (!Ok(MFCreateDXGIDeviceManager(&token, &manager), L"MFCreateDXGIDeviceManager") ||
        !Ok(manager->ResetDevice(device.Get(), token), L"ResetDevice") ||
        !Ok(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
            L"MediaEngineClassFactory")) {
        return false;
    }

    ComPtr<IDXGIDevice> dxgi;
    if (!Ok(device.As(&dxgi), L"IDXGIDevice") ||
        !Ok(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition)), L"DCompositionCreateDevice") ||
        !Ok(composition->CreateSurface(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE, &black),
            L"CreateSurface")) {
        return false;
    }
    ComPtr<ID3D11Texture2D> texture;
    POINT offset{};
    if (!Ok(black->BeginDraw(nullptr, IID_PPV_ARGS(&texture), &offset), L"BeginDraw")) return false;
    const UINT pixel = 0xFF000000;
    const D3D11_BOX box{static_cast<UINT>(offset.x), static_cast<UINT>(offset.y), 0,
                        static_cast<UINT>(offset.x) + 1, static_cast<UINT>(offset.y) + 1, 1};
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    context->UpdateSubresource(texture.Get(), 0, &box, &pixel, 4, 0);
    if (!Ok(black->EndDraw(), L"EndDraw")) return false;

    // Get told about a driver reset or update instead of checking for one.
    ComPtr<ID3D11Device4> device4;
    if (SUCCEEDED(device.As(&device4))) {
        lostEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (lostEvent_ && Ok(device4->RegisterDeviceRemovedEvent(lostEvent_, &lostCookie_), L"DeviceRemovedEvent")) {
            RegisterWaitForSingleObject(
                &lostWait_, lostEvent_,
                [](void* window, BOOLEAN) { PostMessageW(static_cast<HWND>(window), WM_APP_DEVICE_LOST, 0, 0); },
                controller, INFINITE, WT_EXECUTEONLYONCE);
        }
    }
    return true;
}

void VideoSystem::Stop() {
    if (!started_) return;
    if (lostWait_) UnregisterWaitEx(lostWait_, INVALID_HANDLE_VALUE);
    ComPtr<ID3D11Device4> device4;
    if (lostCookie_ && SUCCEEDED(device.As(&device4))) device4->UnregisterDeviceRemoved(lostCookie_);
    if (lostEvent_) CloseHandle(lostEvent_);
    lostWait_ = lostEvent_ = nullptr;
    lostCookie_ = 0;
    device4.Reset();
    black.Reset();
    composition.Reset();
    factory.Reset();
    manager.Reset();
    device.Reset();
    MFShutdown();
    started_ = false;
}

class Player::Notify
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IMFMediaEngineNotify> {
public:
    Notify(HWND window, WPARAM id) : window_(window), id_(id) {}

    // Called on Media Foundation threads.
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR param1, DWORD param2) override {
        switch (event) {
            case MF_MEDIA_ENGINE_EVENT_ERROR:
                errorKind = static_cast<unsigned>(param1);
                errorCode = static_cast<HRESULT>(param2);
                [[fallthrough]];
            case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
            case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
            case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:
                PostMessageW(window_, WM_APP_PLAYER, id_, static_cast<LPARAM>(event));
        }
        return S_OK;
    }

    std::atomic<unsigned> errorKind = 0;
    std::atomic<HRESULT> errorCode = S_OK;

private:
    HWND window_;
    WPARAM id_;
};

Player::Player(VideoSystem& system, std::wstring p, WPARAM i) : path(std::move(p)), id(i), system_(system) {}

std::unique_ptr<Player> Player::Create(VideoSystem& system, const std::wstring& path, WPARAM id) {
    std::unique_ptr<Player> player(new Player(system, path, id));
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        player->Fail(L"The file was moved or deleted.");
        return player;
    }

    player->notify_ = Microsoft::WRL::Make<Notify>(system.controller, id);
    ComPtr<IMFAttributes> options;
    ComPtr<IMFMediaEngine> engine;
    BSTR url = SysAllocString(path.c_str());
    const bool ok =
        url && player->notify_ && Ok(MFCreateAttributes(&options, 3), L"MFCreateAttributes") &&
        Ok(options->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, player->notify_.Get()), L"MEDIA_ENGINE_CALLBACK") &&
        Ok(options->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, system.manager.Get()), L"MEDIA_ENGINE_DXGI_MANAGER") &&
        Ok(options->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM), L"OUTPUT_FORMAT") &&
        Ok(system.factory->CreateInstance(MF_MEDIA_ENGINE_FORCEMUTE, options.Get(), &engine), L"CreateInstance") &&
        Ok(engine.As(&player->engine_), L"IMFMediaEngineEx") &&
        Ok(player->engine_->EnableWindowlessSwapchainMode(TRUE), L"EnableWindowlessSwapchainMode") &&
        Ok(player->engine_->SetMuted(TRUE), L"SetMuted") && Ok(player->engine_->SetLoop(TRUE), L"SetLoop") &&
        Ok(player->engine_->SetAutoPlay(FALSE), L"SetAutoPlay") &&
        Ok(player->engine_->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC), L"SetPreload") &&
        Ok(player->engine_->SetSource(url), L"SetSource");
    SysFreeString(url);
    if (!ok) player->Fail(L"Windows could not start its video player.");
    return player;
}

Player::~Player() {
    if (engine_) engine_->Shutdown();
}

void Player::Fail(std::wstring message) {
    state = State::Failed;
    error = std::move(message);  // App reports and logs it.
}

// Sound is never played, so do not spend time decoding it.
void Player::DropAudio() {
    DWORD count = 0;
    if (FAILED(engine_->GetNumberOfStreams(&count))) return;
    bool changed = false;
    for (DWORD i = 0; i < count; ++i) {
        PROPVARIANT type;
        PropVariantInit(&type);
        if (SUCCEEDED(engine_->GetStreamAttribute(i, MF_MT_MAJOR_TYPE, &type)) && type.vt == VT_CLSID &&
            *type.puuid == MFMediaType_Audio) {
            changed |= SUCCEEDED(engine_->SetStreamSelection(i, FALSE));
        }
        PropVariantClear(&type);
    }
    if (changed) Ok(engine_->ApplyStreamSelections(), L"ApplyStreamSelections");
}

bool Player::RefreshSurface() {
    HANDLE handle = nullptr;
    if (!Ok(engine_->GetVideoSwapchainHandle(&handle), L"GetVideoSwapchainHandle") || !handle) return false;
    ComPtr<IUnknown> next;
    const bool ok = Ok(system_.composition->CreateSurfaceFromHandle(handle, &next), L"CreateSurfaceFromHandle");
    CloseHandle(handle);
    if (ok) surface = next;
    return ok;
}

bool Player::OnEvent(DWORD event) {
    if (state == State::Failed) return false;
    switch (event) {
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: {
            DWORD w = 0, h = 0, ax = 0, ay = 0;
            if (!engine_->HasVideo() || FAILED(engine_->GetNativeVideoSize(&w, &h)) || !w || !h) {
                Fail(L"Windows cannot decode it. Use H.264 video.");
                return true;
            }
            size = {static_cast<LONG>(w), static_cast<LONG>(h)};
            if (SUCCEEDED(engine_->GetVideoAspectRatio(&ax, &ay)) && ax && ay) {
                size.cx = std::max(1L, std::lround(static_cast<double>(h) * ax / ay));
            }
            DropAudio();
            LimitOutput(1.0f);
            return false;
        }
        case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
        case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:
            if (!size.cx) return false;
            if (!RefreshSurface()) {
                if (state == State::Loading && event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) {
                    Fail(L"The graphics driver could not show this video.");
                    return true;
                }
                return false;
            }
            if (event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) state = State::Ready;
            return state == State::Ready;
        case MF_MEDIA_ENGINE_EVENT_ERROR: {
            const HRESULT hr = notify_->errorCode;
            Log(L"Media engine error %u, 0x%08lX", notify_->errorKind.load(), static_cast<unsigned long>(hr));
            Fail(L"The file is damaged or is not H.264 video.");
            return true;
        }
    }
    return false;
}

void Player::SetPlaying(bool playing) {
    if (state != State::Ready || playing == playing_) return;
    if (Ok(playing ? engine_->Play() : engine_->Pause(), playing ? L"Play" : L"Pause")) playing_ = playing;
}

void Player::LimitOutput(float scale) {
    if (!size.cx || state == State::Failed) return;
    scale = std::min(scale, 1.0f);
    // Video surfaces need even sizes.
    const SIZE next{std::max(2L, std::lround(size.cx * scale) & ~1L), std::max(2L, std::lround(size.cy * scale) & ~1L)};
    if (next.cx == output.cx && next.cy == output.cy) return;
    const RECT target{0, 0, next.cx, next.cy};
    const MFARGB border{0, 0, 0, 255};
    if (Ok(engine_->UpdateVideoStream(nullptr, &target, &border), L"UpdateVideoStream")) output = next;
}

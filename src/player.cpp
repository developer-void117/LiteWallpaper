#include "player.h"

#include <dxgi1_4.h>
#include <mferror.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <cmath>
#include <vector>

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
    ComPtr<ID3D11Multithread> multithread;
    if (!Ok(device.As(&multithread), L"ID3D11Multithread")) return false;
    multithread->SetMultithreadProtected(TRUE);

    UINT token = 0;
    if (!Ok(MFCreateDXGIDeviceManager(&token, &manager), L"MFCreateDXGIDeviceManager") ||
        !Ok(manager->ResetDevice(device.Get(), token), L"ResetDevice")) {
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
    // Without this last commit the compositor keeps the removed windows' video, and with it
    // the whole graphics device, alive for as long as the app runs.
    if (composition) Ok(composition->Commit(), L"Final commit");
    composition.Reset();
    manager.Reset();
    device.Reset();
    MFShutdown();
    started_ = false;
}

// DirectComposition allows drawing to only one surface at a time.
std::mutex g_drawing;

// Owns everything the playback thread uses.
class Player::Renderer {
public:
    std::wstring error;
    SIZE size{}, output{};
    double rate = 0;
    ComPtr<IDCompositionSurface> surface;

    bool Open(ID3D11Device* device, IMFDXGIDeviceManager* manager, IDCompositionDevice* composition,
              const std::wstring& file, SIZE screen, bool ownCopy) {
        device_ = device;
        composition_ = composition;
        device->GetImmediateContext(&context_);
        ComPtr<IMFAttributes> options;
        ComPtr<IMFMediaType> native, wanted;
        error = L"The file is damaged or is not H.264 video.";
        if (!Ok(device_.As(&videoDevice_), L"ID3D11VideoDevice") ||
            !Ok(context_.As(&videoContext_), L"ID3D11VideoContext1") ||
            !Ok(MFCreateAttributes(&options, 2), L"MFCreateAttributes") ||
            !Ok(options->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager), L"D3D_MANAGER") ||
            // Copies made by this app have no reordered frames, so the decoder can hold fewer.
            !Ok(options->SetUINT32(MF_LOW_LATENCY, ownCopy), L"LOW_LATENCY") ||
            !Ok(MFCreateSourceReaderFromURL(file.c_str(), options.Get(), &reader_), L"Opening the video") ||
            !Ok(reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE), L"SelectNone") ||
            !Ok(reader_->SetStreamSelection(kVideo, TRUE), L"SelectVideo") ||
            !Ok(reader_->GetNativeMediaType(kVideo, 0, &native), L"GetNativeMediaType")) {
            return false;
        }
        error = L"Windows cannot decode it. Use H.264 video.";
        if (!Ok(MFCreateMediaType(&wanted), L"MFCreateMediaType") ||
            !Ok(wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), L"MAJOR_TYPE") ||
            !Ok(wanted->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), L"SUBTYPE") ||
            !Ok(reader_->SetCurrentMediaType(kVideo, nullptr, wanted.Get()), L"Choosing the decoder")) {
            return false;
        }

        UINT32 width = 0, height = 0, ax = 1, ay = 1;
        MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &width, &height);
        if (FAILED(MFGetAttributeRatio(native.Get(), MF_MT_PIXEL_ASPECT_RATIO, &ax, &ay)) || !ax || !ay) ax = ay = 1;
        if (FAILED(MFGetAttributeRatio(native.Get(), MF_MT_FRAME_RATE, &rateTop_, &rateBottom_)) || !rateTop_ ||
            !rateBottom_) {
            rateTop_ = 30;
            rateBottom_ = 1;
        }
        if (!width || !height) return false;
        rate = static_cast<double>(rateTop_) / rateBottom_;
        rotation_ = MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_ROTATION, 0) / 90 % 4;
        size = {std::max(1L, std::lround(static_cast<double>(width) * ax / ay)), static_cast<LONG>(height)};
        if (rotation_ % 2) std::swap(size.cx, size.cy);
        // Never draw more pixels than the monitor can show.
        const double scale = std::min(1.0, std::max(static_cast<double>(screen.cx) / size.cx,
                                                    static_cast<double>(screen.cy) / size.cy));
        output = {std::max(2L, std::lround(size.cx * scale)), std::max(2L, std::lround(size.cy * scale))};

        // Without a label, players guess the color standard from the height.
        const UINT32 matrix = MFGetAttributeUINT32(native.Get(), MF_MT_YUV_MATRIX, 0);
        const bool sd = matrix ? matrix == MFVideoTransferMatrix_BT601 : height <= 576;
        const bool full = MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_NOMINAL_RANGE, 0) == MFNominalRange_0_255;
        color_ = sd ? (full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601)
                    : (full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);

        error = L"The graphics driver could not show this video.";
        return Ok(composition->CreateSurface(static_cast<UINT>(output.cx), static_cast<UINT>(output.cy),
                                             DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE, &surface),
                  L"CreateSurface");
    }

    // Decodes the next frame, ready to present. `time` is when it is due since
    // the first frame, and keeps growing when the video starts over.
    bool Prepare(LONGLONG& time) {
        error = L"The file is damaged or is not H.264 video.";
        for (int rewinds = 0; rewinds < 2;) {
            DWORD flags = 0;
            LONGLONG at = 0;
            ComPtr<IMFSample> sample;
            if (!Ok(reader_->ReadSample(kVideo, 0, nullptr, &flags, &at, &sample), L"ReadSample")) return false;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) processor_.Reset();
            if (sample) {
                LONGLONG length = 0;
                if (FAILED(sample->GetSampleDuration(&length)) || length <= 0) {
                    length = static_cast<LONGLONG>(1e7 / rate);
                }
                if (first_ < 0) first_ = at;
                end_ = std::max(end_, at + length);
                time = at - first_ + offset_;
                return Select(sample.Get());
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (first_ < 0) break;
                offset_ += end_ - first_;
                PROPVARIANT start{};
                start.vt = VT_I8;
                if (!Ok(reader_->SetCurrentPosition(GUID_NULL, start), L"Rewinding")) return false;
                ++rewinds;
            }
        }
        return false;
    }

    bool Present() {
        error = L"The graphics driver could not show this video.";
        ComPtr<ID3D11Texture2D> target;
        ComPtr<ID3D11VideoProcessorOutputView> out;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc{};
        desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = input_.Get();
        POINT at{};
        std::scoped_lock lock(g_drawing);
        if (!Ok(surface->BeginDraw(nullptr, IID_PPV_ARGS(&target), &at), L"BeginDraw")) return false;
        // The surface can be part of a larger texture.
        const RECT area{at.x, at.y, at.x + output.cx, at.y + output.cy};
        videoContext_->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &area);
        videoContext_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &area);
        const bool drawn =
            Ok(videoDevice_->CreateVideoProcessorOutputView(target.Get(), enumerator_.Get(), &desc, &out),
               L"OutputView") &&
            Ok(videoContext_->VideoProcessorBlt(processor_.Get(), out.Get(), 0, 1, &stream), L"VideoProcessorBlt");
        out.Reset();
        target.Reset();
        return Ok(surface->EndDraw(), L"EndDraw") && drawn && Ok(composition_->Commit(), L"Showing a frame");
    }

private:
    static constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

    // Sets up the conversion from the decoder's textures to the surface.
    bool CreateProcessor(const D3D11_TEXTURE2D_DESC& input) {
        const D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
                                                         {rateTop_, rateBottom_},
                                                         input.Width,
                                                         input.Height,
                                                         {rateTop_, rateBottom_},
                                                         static_cast<UINT>(output.cx),
                                                         static_cast<UINT>(output.cy),
                                                         D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
        enumerator_.Reset();
        processor_.Reset();
        views_.clear();
        if (!Ok(videoDevice_->CreateVideoProcessorEnumerator(&content, &enumerator_), L"VideoProcessorEnumerator") ||
            !Ok(videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_), L"CreateVideoProcessor")) {
            return false;
        }
        // Decoders pad frames, for example from 1080 to 1088 lines. Leave the padding out.
        RECT visible{0, 0, static_cast<LONG>(input.Width), static_cast<LONG>(input.Height)};
        ComPtr<IMFMediaType> type;
        MFVideoArea area{};
        UINT32 width = 0, height = 0;
        if (SUCCEEDED(reader_->GetCurrentMediaType(kVideo, &type))) {
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area),
                                        nullptr)) && area.Area.cx > 0 && area.Area.cy > 0) {
                visible = {area.OffsetX.value, area.OffsetY.value, area.OffsetX.value + area.Area.cx,
                           area.OffsetY.value + area.Area.cy};
            } else if (SUCCEEDED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height))) {
                visible = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
            }
        }
        videoContext_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &visible);
        videoContext_->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, color_);
        videoContext_->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        // No driver "enhancements": they cost power and change the picture.
        videoContext_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
        videoContext_->VideoProcessorSetStreamRotation(processor_.Get(), 0, rotation_ != 0,
                                                       static_cast<D3D11_VIDEO_PROCESSOR_ROTATION>(rotation_));
        return true;
    }

    // The texture holding a decoded frame. Usually the decoder's own; if Windows had to decode
    // on the CPU, the frame is uploaded first.
    bool Texture(IMFSample* sample, ComPtr<ID3D11Texture2D>& texture, UINT& index) {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFDXGIBuffer> dxgi;
        index = 0;
        if (!Ok(sample->GetBufferByIndex(0, &buffer), L"GetBufferByIndex")) return false;
        if (SUCCEEDED(buffer.As(&dxgi))) {
            return Ok(dxgi->GetResource(IID_PPV_ARGS(&texture)), L"GetResource") &&
                   Ok(dxgi->GetSubresourceIndex(&index), L"GetSubresourceIndex");
        }
        ComPtr<IMFMediaType> type;
        UINT32 width = 0, height = 0;
        LONG stride = 0;
        if (!Ok(reader_->GetCurrentMediaType(kVideo, &type), L"GetCurrentMediaType") ||
            !Ok(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height), L"FRAME_SIZE")) {
            return false;
        }
        stride = static_cast<LONG>(MFGetAttributeUINT32(type.Get(), MF_MT_DEFAULT_STRIDE, width));
        if (!upload_ || !processor_) {
            const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_NV12, width, height, 1, 1, D3D11_BIND_DECODER);
            upload_.Reset();
            if (!Ok(device_->CreateTexture2D(&desc, nullptr, &upload_), L"CreateTexture2D")) return false;
        }
        BYTE* data = nullptr;
        DWORD bytes = 0;
        if (!Ok(buffer->Lock(&data, nullptr, &bytes), L"Lock")) return false;
        const bool whole = stride > 0 && bytes >= static_cast<ULONGLONG>(stride) * height * 3 / 2;
        if (whole) context_->UpdateSubresource(upload_.Get(), 0, nullptr, data, static_cast<UINT>(stride), 0);
        buffer->Unlock();
        texture = upload_;
        return whole;
    }

    // Makes a decoded frame the one that Present draws.
    bool Select(IMFSample* sample) {
        ComPtr<ID3D11Texture2D> texture;
        UINT index = 0;
        if (!Texture(sample, texture, index)) return false;
        error = L"The graphics driver could not show this video.";
        if (!processor_) {
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            if (!CreateProcessor(desc)) return false;
        }
        // The decoder reuses a few textures, so their views are kept.
        auto view = std::find_if(views_.begin(), views_.end(),
                                 [&](const View& v) { return v.texture == texture && v.index == index; });
        if (view == views_.end()) {
            if (views_.size() >= 64) views_.clear();
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
            desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            desc.Texture2D.ArraySlice = index;
            View next{texture, index, nullptr};
            if (!Ok(videoDevice_->CreateVideoProcessorInputView(texture.Get(), enumerator_.Get(), &desc, &next.view),
                    L"InputView")) {
                return false;
            }
            view = views_.insert(views_.end(), std::move(next));
        }
        input_ = view->view;
        sample_ = sample;
        return true;
    }

    struct View {
        ComPtr<ID3D11Texture2D> texture;
        UINT index;
        ComPtr<ID3D11VideoProcessorInputView> view;
    };

    ComPtr<ID3D11Device> device_;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<ID3D11VideoProcessorInputView> input_;
    ComPtr<IMFSample> sample_;  // Keeps the decoder from reusing the frame before it is drawn.
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext1> videoContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    ComPtr<ID3D11Texture2D> upload_;
    std::vector<View> views_;
    ComPtr<IMFSourceReader> reader_;
    DXGI_COLOR_SPACE_TYPE color_ = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    UINT32 rateTop_ = 0, rateBottom_ = 0, rotation_ = 0;
    LONGLONG first_ = -1, end_ = 0, offset_ = 0;
};

Player::Player(VideoSystem& system, std::wstring p, std::wstring s, SIZE box, WPARAM i)
    : path(std::move(p)), source(std::move(s)), screen(box), id(i), controller_(system.controller),
      wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    const DWORD attributes = GetFileAttributesW(source.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        Report(State::Failed, L"The file was moved or deleted.");
        return;
    }
    thread_ = std::thread([this, device = system.device, manager = system.manager,
                           composition = system.composition] {
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        Run(device.Get(), manager.Get(), composition.Get());
        if (com) CoUninitialize();
    });
}

Player::~Player() {
    {
        std::scoped_lock lock(mutex_);
        stop_ = true;
    }
    SetEvent(wake_.get());
    if (thread_.joinable()) thread_.join();
}

void Player::Report(State next, std::wstring message) {
    {
        std::scoped_lock lock(mutex_);
        shared_.state = next;
        shared_.error = std::move(message);  // App reports and logs it.
    }
    PostMessageW(controller_, WM_APP_PLAYER, id, 0);
}

bool Player::OnEvent() {
    std::scoped_lock lock(mutex_);
    if (shared_.state == state) return false;
    state = shared_.state;
    error = shared_.error;
    size = shared_.size;
    output = shared_.output;
    rate = shared_.rate;
    surface = shared_.surface;
    return true;
}

void Player::SetPlaying(bool playing) {
    if (state != State::Ready || playing == playing_) return;
    playing_ = playing;
    {
        std::scoped_lock lock(mutex_);
        wanted_ = playing;
    }
    SetEvent(wake_.get());
}

void Player::Run(ID3D11Device* device, IMFDXGIDeviceManager* manager, IDCompositionDevice* composition) {
    Renderer renderer;
    LONGLONG due = 0;
    if (!renderer.Open(device, manager, composition, source, screen, source != path) || !renderer.Prepare(due) ||
        !renderer.Present()) {
        Report(State::Failed, renderer.error);
        return;
    }
    {
        std::scoped_lock lock(mutex_);
        shared_.size = renderer.size;
        shared_.output = renderer.output;
        shared_.rate = renderer.rate;
        shared_.surface = renderer.surface;
    }
    Report(State::Ready, {});

    // Precise without raising the timer rate of the whole PC.
    const UniqueHandle timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                    TIMER_MODIFY_STATE | SYNCHRONIZE));
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    const auto now = [&] {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return static_cast<LONGLONG>(static_cast<double>(t.QuadPart) * 1e7 / static_cast<double>(frequency.QuadPart));
    };
    constexpr LONGLONG kTooLate = 2'000'000;  // 0.2 seconds
    LONGLONG start = 0;       // When the first frame would have been shown.
    bool prepared = false;    // The next frame is decoded and waits for its time.
    bool running = false;
    for (;;) {
        bool wanted;
        {
            std::scoped_lock lock(mutex_);
            if (stop_) return;
            wanted = wanted_;
        }
        if (!wanted) {
            running = false;
            WaitForSingleObject(wake_.get(), INFINITE);
            continue;
        }
        if (!running) start = now() - due;  // Go on from the frame that is showing.
        if (!prepared && !renderer.Prepare(due)) break;
        prepared = running = true;
        const LONGLONG early = start + due - now();
        if (early > 0) {
            LARGE_INTEGER time;
            time.QuadPart = -early;
            const HANDLE handles[] = {wake_.get(), timer.get()};
            const bool set = timer && SetWaitableTimer(timer.get(), &time, 0, nullptr, nullptr, FALSE);
            if (WaitForMultipleObjects(set ? 2 : 1, handles, FALSE,
                                       set ? INFINITE : static_cast<DWORD>(early / 10000) + 1) == WAIT_OBJECT_0) {
                continue;
            }
        } else if (early < -kTooLate) {
            start = now() - due;  // The PC was busy. Do not rush to catch up.
        }
        if (!renderer.Present()) break;
        prepared = false;
    }
    Report(State::Failed, renderer.error);
}

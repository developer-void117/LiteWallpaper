#include "loop_source.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/implements.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>

#include "log.h"

namespace {

using namespace Microsoft::WRL;
constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

class WorkItem : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFAsyncCallback> {
public:
    explicit WorkItem(std::function<void()> work) : work_(std::move(work)) {}
    STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult*) override {
        std::exchange(work_, nullptr)();
        return S_OK;
    }

private:
    std::function<void()> work_;
};

HRESULT RunOn(DWORD queue, std::function<void()> work) {
    const auto item = Make<WorkItem>(std::move(work));
    return item ? MFPutWorkItem2(queue, 0, item.Get(), nullptr) : E_OUTOFMEMORY;
}

// The event half that a media source and its stream have in common.
template <typename Interface>
class WithEvents
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ChainInterfaces<Interface, IMFMediaEventGenerator>> {
public:
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override { return events_->GetEvent(flags, event); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override {
        return events_->BeginGetEvent(callback, state);
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override {
        return events_->EndGetEvent(result, event);
    }
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) override {
        return events_->QueueEventParamVar(type, extended, status, value);
    }

protected:
    ComPtr<IMFMediaEventQueue> events_;
};

class Stream : public WithEvents<IMFMediaStream> {
public:
    ~Stream() override {
        if (queue_) MFUnlockWorkQueue(queue_);
    }

    HRESULT Open(IMFMediaSource* source, const std::wstring& path) {
        source_ = source;
        ComPtr<IMFMediaType> type;
        ComPtr<IMFMediaTypeHandler> handler;
        HRESULT hr = MFCreateEventQueue(&events_);
        if (SUCCEEDED(hr)) hr = MFAllocateSerialWorkQueue(MFASYNC_CALLBACK_QUEUE_MULTITHREADED, &queue_);
        if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader_);
        if (SUCCEEDED(hr)) {
            hr = reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        }
        if (SUCCEEDED(hr)) hr = reader_->SetStreamSelection(kVideo, TRUE);
        if (SUCCEEDED(hr)) hr = reader_->GetNativeMediaType(kVideo, 0, &type);
        if (SUCCEEDED(hr)) hr = reader_->SetCurrentMediaType(kVideo, nullptr, type.Get());  // Still compressed.
        if (SUCCEEDED(hr)) hr = MFCreateStreamDescriptor(1, 1, type.GetAddressOf(), &descriptor_);
        if (SUCCEEDED(hr)) hr = descriptor_->GetMediaTypeHandler(&handler);
        if (SUCCEEDED(hr)) hr = handler->SetCurrentMediaType(type.Get());
        return hr;
    }

    IMFStreamDescriptor* Descriptor() const { return descriptor_.Get(); }

    STDMETHODIMP GetMediaSource(IMFMediaSource** source) override {
        std::scoped_lock lock(mutex_);
        return source_ ? source_.CopyTo(source) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** descriptor) override {
        return descriptor_.CopyTo(descriptor);
    }

    // The player wants one more frame. Reading happens on our own queue, in order.
    STDMETHODIMP RequestSample(IUnknown* token) override {
        {
            std::scoped_lock lock(mutex_);
            if (!source_) return MF_E_SHUTDOWN;
            requests_.push_back(token);
        }
        return RunOn(queue_, [self = ComPtr<Stream>(this)] { self->Deliver(); });
    }

    void Start(const PROPVARIANT& position) {
        if (position.vt != VT_EMPTY) {  // Not a resume: begin at the first frame.
            RunOn(queue_, [self = ComPtr<Stream>(this)] {
                if (self->sent_ && SUCCEEDED(self->Rewind())) self->offset_ = 0;
            });
        }
        events_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &position);
    }

    void Stop() {
        std::scoped_lock lock(mutex_);
        requests_.clear();
    }

    void Close() {
        std::scoped_lock lock(mutex_);
        requests_.clear();
        source_.Reset();
        events_->Shutdown();
    }

private:
    HRESULT Rewind() {
        PROPVARIANT start{};
        start.vt = VT_I8;
        return reader_->SetCurrentPosition(GUID_NULL, start);
    }

    HRESULT Read(IMFSample** out) {
        for (int rewinds = 0; rewinds < 2;) {
            DWORD flags = 0;
            LONGLONG time = 0;
            ComPtr<IMFSample> sample;
            HRESULT hr = reader_->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample);
            if (FAILED(hr)) return hr;
            if (sample) {
                LONGLONG length = 0;
                if (FAILED(sample->GetSampleDuration(&length))) length = 0;
                first_ = std::min(first_, time);
                end_ = std::max(end_, time + length);
                sent_ = true;
                sample->SetSampleTime(time + offset_);
                UINT64 decode = 0;
                if (SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &decode))) {
                    sample->SetUINT64(MFSampleExtension_DecodeTimestamp, decode + static_cast<UINT64>(offset_));
                }
                // After a rewind the reader marks a jump, which would make the decoder start over.
                if (offset_ > 0) sample->DeleteItem(MFSampleExtension_Discontinuity);
                *out = sample.Detach();
                return S_OK;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (end_ <= first_) break;
                offset_ += end_ - first_;  // The first frame follows directly after the last one.
                hr = Rewind();
                if (FAILED(hr)) return hr;
                ++rewinds;
            }
        }
        return MF_E_INVALID_STREAM_DATA;
    }

    void Deliver() {
        ComPtr<IUnknown> token;
        ComPtr<IMFMediaSource> source;
        {
            std::scoped_lock lock(mutex_);
            if (!source_ || requests_.empty()) return;
            source = source_;
            token = requests_.front();
            requests_.pop_front();
        }
        ComPtr<IMFSample> sample;
        HRESULT hr = Read(&sample);
        if (SUCCEEDED(hr) && token) hr = sample->SetUnknown(MFSampleExtension_Token, token.Get());
        if (SUCCEEDED(hr)) {
            events_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
        } else {
            source->QueueEvent(MEError, GUID_NULL, hr, nullptr);
        }
    }

    std::mutex mutex_;  // Guards source_ and requests_.
    ComPtr<IMFMediaSource> source_;
    std::deque<ComPtr<IUnknown>> requests_;
    DWORD queue_ = 0;
    ComPtr<IMFStreamDescriptor> descriptor_;

    // Only used on queue_.
    ComPtr<IMFSourceReader> reader_;
    bool sent_ = false;
    LONGLONG first_ = std::numeric_limits<LONGLONG>::max();
    LONGLONG end_ = 0;
    LONGLONG offset_ = 0;
};

class Source : public WithEvents<IMFMediaSource> {
public:
    HRESULT Open(const std::wstring& path) {
        HRESULT hr = MFCreateEventQueue(&events_);
        if (FAILED(hr)) return hr;
        stream_ = Make<Stream>();
        return stream_ ? stream_->Open(this, path) : E_OUTOFMEMORY;
    }

    STDMETHODIMP GetCharacteristics(DWORD* out) override {
        *out = MFMEDIASOURCE_CAN_PAUSE;
        return Check();
    }

    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** out) override {
        HRESULT hr = Check();
        if (FAILED(hr)) return hr;
        IMFStreamDescriptor* streams[] = {stream_->Descriptor()};
        ComPtr<IMFPresentationDescriptor> descriptor;
        hr = MFCreatePresentationDescriptor(1, streams, &descriptor);
        if (SUCCEEDED(hr)) hr = descriptor->SelectStream(0);
        if (SUCCEEDED(hr)) *out = descriptor.Detach();
        return hr;
    }

    STDMETHODIMP Start(IMFPresentationDescriptor*, const GUID* format, const PROPVARIANT* position) override {
        const HRESULT hr = Check();
        if (FAILED(hr)) return hr;
        if (format && *format != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
        events_->QueueEventParamUnk(std::exchange(started_, true) ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK,
                                    static_cast<IMFMediaStream*>(stream_.Get()));
        events_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, position);
        stream_->Start(*position);
        return S_OK;
    }

    STDMETHODIMP Stop() override {
        const HRESULT hr = Check();
        if (FAILED(hr)) return hr;
        stream_->Stop();
        stream_->QueueEvent(MEStreamStopped, GUID_NULL, S_OK, nullptr);
        return QueueEvent(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }

    STDMETHODIMP Pause() override {
        const HRESULT hr = Check();
        if (FAILED(hr)) return hr;
        stream_->QueueEvent(MEStreamPaused, GUID_NULL, S_OK, nullptr);
        return QueueEvent(MESourcePaused, GUID_NULL, S_OK, nullptr);
    }

    STDMETHODIMP Shutdown() override {
        if (closed_.exchange(true)) return MF_E_SHUTDOWN;
        stream_->Close();
        return events_->Shutdown();
    }

private:
    HRESULT Check() const { return closed_ ? MF_E_SHUTDOWN : S_OK; }

    ComPtr<Stream> stream_;
    std::atomic<bool> closed_ = false;
    bool started_ = false;
};

class Extension : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFMediaEngineExtension> {
public:
    explicit Extension(std::wstring path) : path_(std::move(path)) {}

    STDMETHODIMP CanPlayType(BOOL, BSTR, MF_MEDIA_ENGINE_CANPLAY* answer) override {
        *answer = MF_MEDIA_ENGINE_CANPLAY_MAYBE;
        return S_OK;
    }

    STDMETHODIMP BeginCreateObject(BSTR, IMFByteStream*, MF_OBJECT_TYPE type, IUnknown** cancel,
                                   IMFAsyncCallback* callback, IUnknown* state) override {
        if (cancel) *cancel = nullptr;
        if (type != MF_OBJECT_MEDIASOURCE) return MF_E_UNEXPECTED;
        ComPtr<IMFAsyncResult> result;
        const auto holder = Make<Source>();
        if (!holder) return E_OUTOFMEMORY;
        const HRESULT hr = MFCreateAsyncResult(static_cast<IMFMediaSource*>(holder.Get()), callback, state, &result);
        if (FAILED(hr)) return hr;
        // Opening the file can be slow, so the caller does not wait for it.
        return RunOn(MFASYNC_CALLBACK_QUEUE_LONG_FUNCTION, [holder, result, path = path_] {
            result->SetStatus(holder->Open(path));
            MFInvokeCallback(result.Get());
        });
    }

    STDMETHODIMP CancelObjectCreation(IUnknown*) override { return S_OK; }

    STDMETHODIMP EndCreateObject(IMFAsyncResult* result, IUnknown** object) override {
        *object = nullptr;
        const HRESULT hr = result->GetStatus();
        return SUCCEEDED(hr) ? result->GetObject(object) : hr;
    }

private:
    const std::wstring path_;
};

}  // namespace

ComPtr<IMFMediaEngineExtension> MakeLoopingSource(const std::wstring& path) { return Make<Extension>(path); }

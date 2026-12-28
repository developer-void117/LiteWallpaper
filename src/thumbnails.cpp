#include "thumbnails.h"

#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>
#include <tuple>

#include "log.h"
#include "util.h"

namespace fs = std::filesystem;

struct ThumbnailLoader::Shared {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::pair<std::wstring, bool>> queue;  // Path, and whether it is the large one.
    std::vector<Thumbnail> done;
    bool stop = false;
    HWND window = nullptr;
    UINT message = 0;
};

namespace {

constexpr SIZE kCard{640, 360};
constexpr SIZE kPreview{1920, 1080};
constexpr SIZE Wanted(bool large) { return large ? kPreview : kCard; }
constexpr ULONGLONG kCacheLimit = 20ull * 1024 * 1024;
constexpr ULONGLONG kCacheTarget = 15ull * 1024 * 1024;

fs::path CacheDir() { return DataDir().empty() ? fs::path{} : DataDir() / L"thumbnails"; }

// The name depends on path, size and date, so a changed video gets a new thumbnail.
fs::path CacheFile(const std::wstring& path, bool large) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (CacheDir().empty() || !GetFileAttributesExW(LongPath(path).c_str(), GetFileExInfoStandard, &data)) return {};
    unsigned long long hash = 14695981039346656037ull;  // FNV-1a
    const auto mix = [&hash](const void* bytes, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            hash = (hash ^ static_cast<const unsigned char*>(bytes)[i]) * 1099511628211ull;
        }
    };
    mix(path.data(), path.size() * sizeof(wchar_t));
    mix(&data.nFileSizeHigh, sizeof(DWORD));
    mix(&data.nFileSizeLow, sizeof(DWORD));
    mix(&data.ftLastWriteTime, sizeof(FILETIME));
    wchar_t name[32];
    swprintf_s(name, L"%016llx%s.jpg", hash, large ? L"-large" : L"");
    return CacheDir() / name;
}

void PruneCache() {
    struct Entry {
        fs::path path;
        ULONGLONG size;
        fs::file_time_type time;
    };
    std::vector<Entry> entries;
    ULONGLONG total = 0;
    std::error_code ec;
    for (const auto& file : fs::directory_iterator(CacheDir(), ec)) {
        if (file.path().extension() != L".jpg") continue;
        const Entry entry{file.path(), file.file_size(ec), file.last_write_time(ec)};
        total += entry.size;
        entries.push_back(entry);
    }
    if (total <= kCacheLimit) return;
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
    for (const Entry& entry : entries) {
        if (total <= kCacheTarget) break;
        if (fs::remove(entry.path, ec)) total -= entry.size;
    }
}

bool CopyPixels(IWICImagingFactory* wic, IWICBitmapSource* source, Thumbnail& out) {
    ComPtr<IWICBitmapSource> converted;
    if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, source, &converted)) ||
        FAILED(converted->GetSize(&out.width, &out.height)) || !out.width || !out.height) {
        return false;
    }
    const UINT width = static_cast<UINT>(Wanted(out.large).cx), height = static_cast<UINT>(Wanted(out.large).cy);
    if (out.width > width * 5 / 4 || out.height > height * 2) {
        const double scale = std::max(double(width) / out.width, double(height) / out.height);
        out.width = std::max(1u, static_cast<UINT>(out.width * scale));
        out.height = std::max(1u, static_cast<UINT>(out.height * scale));
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(converted.Get(), out.width, out.height, WICBitmapInterpolationModeFant))) {
            return false;
        }
        converted = scaler;
    }
    out.pixels.resize(static_cast<size_t>(out.width) * out.height * 4);
    return SUCCEEDED(converted->CopyPixels(nullptr, out.width * 4, static_cast<UINT>(out.pixels.size()),
                                           out.pixels.data()));
}

// A JPEG that was only partly written still opens, but its end is missing.
bool IsWhole(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    char end[2]{};
    return in.seekg(-2, std::ios::end) && in.read(end, 2) && end[0] == '\xFF' && end[1] == '\xD9';
}

bool ReadCache(IWICImagingFactory* wic, const fs::path& file, Thumbnail& out) {
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    return !file.empty() && IsWhole(file) &&
           SUCCEEDED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                    WICDecodeMetadataCacheOnDemand, &decoder)) &&
           SUCCEEDED(decoder->GetFrame(0, &frame)) && CopyPixels(wic, frame.Get(), out);
}

bool Encode(IWICImagingFactory* wic, const fs::path& file, Thumbnail& thumb) {
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICBitmapSource> rgb;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    return SUCCEEDED(wic->CreateBitmapFromMemory(thumb.width, thumb.height, GUID_WICPixelFormat32bppPBGRA,
                                                 thumb.width * 4, static_cast<UINT>(thumb.pixels.size()),
                                                 thumb.pixels.data(), &bitmap)) &&
           SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat24bppBGR, bitmap.Get(), &rgb)) &&
           SUCCEEDED(wic->CreateStream(&stream)) &&
           SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
           SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
           SUCCEEDED(frame->WriteSource(rgb.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
}

// Written beside the real file and swapped in, so half a picture is never kept.
bool WriteCache(IWICImagingFactory* wic, const fs::path& file, Thumbnail& thumb) {
    if (file.empty()) return false;
    std::error_code ec;
    fs::create_directories(CacheDir(), ec);
    const std::wstring temp = file.wstring() + L".tmp";
    if (Encode(wic, temp, thumb) && MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(temp.c_str());
    return false;
}

bool Extract(IWICImagingFactory* wic, const std::wstring& path, Thumbnail& out) {
    ComPtr<IShellItemImageFactory> item;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)))) return false;
    HBITMAP handle = nullptr;
    if (FAILED(item->GetImage(Wanted(out.large), SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &handle))) {
        return false;
    }
    ComPtr<IWICBitmap> bitmap;
    const bool ok = SUCCEEDED(wic->CreateBitmapFromHBITMAP(handle, nullptr, WICBitmapIgnoreAlpha, &bitmap)) &&
                    CopyPixels(wic, bitmap.Get(), out);
    DeleteObject(handle);
    return ok;
}

}  // namespace

ThumbnailLoader::ThumbnailLoader(HWND window, UINT message) : shared_(std::make_shared<Shared>()) {
    shared_->window = window;
    shared_->message = message;
    std::thread([shared = shared_] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        {
            ComPtr<IWICImagingFactory> wic;
            const bool ready = Ok(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                   IID_PPV_ARGS(&wic)),
                                  L"WICImagingFactory");
            bool added = false;
            while (ready) {
                Thumbnail thumb;
                {
                    std::unique_lock lock(shared->mutex);
                    shared->wake.wait(lock, [&] { return shared->stop || !shared->queue.empty(); });
                    if (shared->stop) break;
                    std::tie(thumb.path, thumb.large) = std::move(shared->queue.front());
                    shared->queue.pop_front();
                }
                const fs::path file = CacheFile(thumb.path, thumb.large);
                if (!ReadCache(wic.Get(), file, thumb)) {
                    if (Extract(wic.Get(), thumb.path, thumb)) {
                        added |= WriteCache(wic.Get(), file, thumb);
                    } else {
                        thumb.pixels.clear();
                    }
                }
                thumb.tried = true;
                std::scoped_lock lock(shared->mutex);
                if (shared->stop) break;
                shared->done.push_back(std::move(thumb));
                PostMessageW(shared->window, shared->message, 0, 0);
            }
            if (added) PruneCache();
        }
        CoUninitialize();
    }).detach();
}

ThumbnailLoader::~ThumbnailLoader() {
    {
        std::scoped_lock lock(shared_->mutex);
        shared_->stop = true;
        shared_->queue.clear();
        shared_->done.clear();
    }
    shared_->wake.notify_all();
}

void ThumbnailLoader::Load(const std::wstring& preview, std::vector<std::wstring> paths) {
    {
        std::scoped_lock lock(shared_->mutex);
        shared_->queue.clear();
        if (!preview.empty()) shared_->queue.push_back({preview, true});
        for (std::wstring& path : paths) shared_->queue.push_back({std::move(path), false});
    }
    shared_->wake.notify_all();
}

std::vector<Thumbnail> ThumbnailLoader::Take() {
    std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->done, {});
}

#include "optimizer.h"

#include <codecapi.h>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

#include "log.h"
#include "util.h"
#include "video_file.h"

namespace fs = std::filesystem;

namespace {

constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr ULONGLONG kCacheLimit = 1024ull * 1024 * 1024;  // All copies together.
constexpr ULONGLONG kCopyLimit = 768ull * 1024 * 1024;    // One copy.
constexpr double kBitsPerPixel = 0.11;  // Visually the same as the original at these sizes.

fs::path CacheDir() { return DataDir().empty() ? fs::path{} : DataDir() / L"optimized"; }

// Named after everything that affects the copy, so a changed video or monitor gets a new one.
fs::path CacheFile(const OptimizeJob& job) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (CacheDir().empty() || !GetFileAttributesExW(LongPath(job.path).c_str(), GetFileExInfoStandard, &data)) return {};
    unsigned long long hash = 14695981039346656037ull;  // FNV-1a
    const auto mix = [&hash](const void* bytes, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            hash = (hash ^ static_cast<const unsigned char*>(bytes)[i]) * 1099511628211ull;
        }
    };
    mix(job.path.data(), job.path.size() * sizeof(wchar_t));
    mix(&data.nFileSizeHigh, sizeof(DWORD));
    mix(&data.nFileSizeLow, sizeof(DWORD));
    mix(&data.ftLastWriteTime, sizeof(FILETIME));
    mix(&job.screen, sizeof(SIZE));
    mix(&job.power, sizeof(job.power));
    wchar_t name[32];
    swprintf_s(name, L"%016llx.mp4", hash);
    return CacheDir() / name;
}

bool CreateManager(ComPtr<IMFDXGIDeviceManager>& manager) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Multithread> multithread;
    UINT token = 0;
    if (!Ok(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                              D3D11_SDK_VERSION, &device, nullptr, nullptr),
            L"D3D11CreateDevice") ||
        !Ok(device.As(&multithread), L"ID3D11Multithread")) {
        return false;
    }
    multithread->SetMultithreadProtected(TRUE);
    return Ok(MFCreateDXGIDeviceManager(&token, &manager), L"MFCreateDXGIDeviceManager") &&
           Ok(manager->ResetDevice(device.Get(), token), L"ResetDevice");
}

}  // namespace

namespace {

// True if every frame is there and stored in the order it is shown, which the player relies on.
bool CheckCopy(const fs::path& file, ULONGLONG frames) {
    ComPtr<IMFSourceReader> reader;
    if (!Ok(MFCreateSourceReaderFromURL(file.c_str(), nullptr, &reader), L"Opening the copy")) return false;
    LONGLONG last = -1;
    for (ULONGLONG count = 0;;) {
        DWORD flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        if (!Ok(reader->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample), L"Reading the copy")) return false;
        if (sample) {
            if (time <= last) return false;
            last = time;
            ++count;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return count == frames;
    }
}

// `running` is asked before each frame; `progress` gets 0 to 100.
template <typename Running, typename Progress>
Optimizer::Result Convert(const OptimizeJob& job, const fs::path& out, Running running, Progress progress) {
    using Result = Optimizer::Result;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<IMFAttributes> options;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> native;
    if (!CreateManager(manager) || !Ok(MFCreateAttributes(&options, 4), L"MFCreateAttributes") ||
        !Ok(options->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get()), L"D3D_MANAGER") ||
        !Ok(options->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE), L"HARDWARE_TRANSFORMS") ||
        !Ok(options->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE), L"VIDEO_PROCESSING") ||
        !Ok(OpenVideo(job.path, options.Get(), &reader), L"SourceReader") ||
        !Ok(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE), L"SelectNone") ||
        !Ok(reader->SetStreamSelection(kVideo, TRUE), L"SelectVideo") ||
        !Ok(reader->GetNativeMediaType(kVideo, 0, &native), L"GetNativeMediaType")) {
        return Result::Failed;
    }

    UINT32 width = 0, height = 0, rate = 0, per = 0, ax = 1, ay = 1;
    MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &width, &height);
    MFGetAttributeRatio(native.Get(), MF_MT_FRAME_RATE, &rate, &per);
    MFGetAttributeRatio(native.Get(), MF_MT_PIXEL_ASPECT_RATIO, &ax, &ay);
    if (!width || !height || !rate || !per) return Result::NotNeeded;
    // Unusual videos are played as they are instead of risking a wrong picture.
    if (MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_ROTATION, 0) != 0 || ax != ay) return Result::NotNeeded;
    const double scale = std::min(1.0, std::max(static_cast<double>(job.screen.cx) / width,
                                                static_cast<double>(job.screen.cy) / height));
    const double fps = static_cast<double>(rate) / per;
    // Whole steps only, so the frames that stay are evenly spaced: 60 -> 30, 50 -> 25.
    const UINT32 keep = job.power == Power::Lowest && fps > 46 ? static_cast<UINT32>(std::lround(fps / 30)) : 1;
    if (scale > 0.9 && keep == 1) return Result::NotNeeded;
    const UINT32 w = static_cast<UINT32>(std::lround(width * scale)) & ~1u;
    const UINT32 h = static_cast<UINT32>(std::lround(height * scale)) & ~1u;

    PROPVARIANT value{};
    LONGLONG duration = 0;
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION,
                                                   &value)) && value.vt == VT_UI8) {
        duration = static_cast<LONGLONG>(value.uhVal.QuadPart);
    }
    PropVariantClear(&value);
    const double seconds = static_cast<double>(duration) / 1e7;
    const UINT32 bitrate = static_cast<UINT32>(std::clamp(kBitsPerPixel * w * h * fps / keep, 2e6, 60e6));
    const ULONGLONG expected = static_cast<ULONGLONG>(bitrate / 8.0 * seconds);
    ULARGE_INTEGER available{};
    if (seconds <= 0 || expected > kCopyLimit ||
        !GetDiskFreeSpaceExW(out.parent_path().c_str(), &available, nullptr, nullptr) ||
        available.QuadPart < expected * 2 + kCacheLimit) {
        return Result::NotNeeded;
    }

    // The graphics card decodes, scales and encodes; frames never reach system memory.
    ComPtr<IMFMediaType> frame, encoded;
    if (!Ok(MFCreateMediaType(&frame), L"MFCreateMediaType") ||
        !Ok(frame->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), L"MAJOR_TYPE") ||
        !Ok(frame->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), L"SUBTYPE") ||
        !Ok(frame->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), L"INTERLACE") ||
        !Ok(MFSetAttributeSize(frame.Get(), MF_MT_FRAME_SIZE, w, h), L"FRAME_SIZE") ||
        !Ok(MFSetAttributeRatio(frame.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1), L"ASPECT") ||
        !Ok(MFSetAttributeRatio(frame.Get(), MF_MT_FRAME_RATE, rate, per), L"FRAME_RATE")) {
        return Result::Failed;
    }
    // Keep the original's colors. Without a label, players guess from the height, so guess the same.
    const bool hd = height > 576;
    const std::pair<GUID, UINT32> colors[] = {
        {MF_MT_YUV_MATRIX, hd ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601},
        {MF_MT_VIDEO_PRIMARIES, hd ? MFVideoPrimaries_BT709 : MFVideoPrimaries_SMPTE170M},
        {MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709},
        {MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235}};
    for (const auto& [key, fallback] : colors) {
        const UINT32 current = MFGetAttributeUINT32(native.Get(), key, 0);
        frame->SetUINT32(key, current ? current : fallback);
    }
    if (!Ok(reader->SetCurrentMediaType(kVideo, nullptr, frame.Get()), L"SetCurrentMediaType")) return Result::Failed;

    ComPtr<IMFAttributes> writerOptions;
    ComPtr<IMFSinkWriter> writer;
    DWORD stream = 0;
    if (!Ok(MFCreateMediaType(&encoded), L"MFCreateMediaType") ||
        !Ok(frame->CopyAllItems(encoded.Get()), L"CopyAllItems") ||
        !Ok(encoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264), L"SUBTYPE") ||
        !Ok(encoded->SetUINT32(MF_MT_AVG_BITRATE, bitrate), L"BITRATE") ||
        !Ok(encoded->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High), L"PROFILE") ||
        // The player counts on frames being stored in the order they are shown.
        !Ok(encoded->SetUINT32(MF_MT_VIDEO_NO_FRAME_ORDERING, TRUE), L"FRAME_ORDERING") ||
        !Ok(MFSetAttributeRatio(encoded.Get(), MF_MT_FRAME_RATE, rate, per * keep), L"FRAME_RATE") ||
        !Ok(MFSetAttributeRatio(frame.Get(), MF_MT_FRAME_RATE, rate, per * keep), L"FRAME_RATE") ||
        !Ok(MFCreateAttributes(&writerOptions, 2), L"MFCreateAttributes") ||
        !Ok(writerOptions->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, manager.Get()), L"D3D_MANAGER") ||
        !Ok(writerOptions->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE), L"HARDWARE_TRANSFORMS") ||
        !Ok(MFCreateSinkWriterFromURL(out.c_str(), nullptr, writerOptions.Get(), &writer), L"SinkWriter") ||
        !Ok(writer->AddStream(encoded.Get(), &stream), L"AddStream") ||
        !Ok(writer->SetInputMediaType(stream, frame.Get(), nullptr), L"SetInputMediaType") ||
        !Ok(writer->BeginWriting(), L"BeginWriting")) {
        return Result::Failed;
    }

    LONGLONG first = -1;
    ULONGLONG index = 0, written = 0;
    for (;;) {
        if (!running()) return Result::Failed;
        DWORD flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        if (!Ok(reader->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample), L"ReadSample")) return Result::Failed;
        if (sample && index++ % keep == 0) {
            if (first < 0) first = time;
            LONGLONG length = 0;
            sample->GetSampleDuration(&length);
            // The last frame may stand for fewer; the loop stays exactly as long as it was.
            const LONGLONG left = duration - (time - first);
            length *= keep;
            if (left > 0 && left < length) length = left;
            if (!Ok(sample->SetSampleTime(time - first), L"SetSampleTime") ||
                !Ok(sample->SetSampleDuration(length), L"SetSampleDuration") ||
                !Ok(writer->WriteSample(stream, sample.Get()), L"WriteSample")) {
                return Result::Failed;
            }
            ++written;
            progress(static_cast<int>(std::min<LONGLONG>(99, (time - first) * 100 / duration)));
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    if (!written || !Ok(writer->Finalize(), L"Finalize")) return Result::Failed;
    writer.Reset();
    return CheckCopy(out, written) ? Result::Done : Result::Failed;
}

}  // namespace

std::wstring FindOptimized(const OptimizeJob& job) {
    if (job.power == Power::Original) return {};
    const fs::path file = CacheFile(job);
    return !file.empty() && GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES ? file.wstring()
                                                                                       : std::wstring{};
}

void PruneOptimized(const std::vector<std::wstring>& inUse) {
    struct Entry {
        fs::path path;
        ULONGLONG size;
        fs::file_time_type time;
    };
    std::vector<Entry> entries;
    ULONGLONG total = 0;
    std::error_code ec;
    for (const auto& file : fs::directory_iterator(CacheDir(), ec)) {
        if (file.path().extension() != L".mp4") continue;
        const Entry entry{file.path(), file.file_size(ec), file.last_write_time(ec)};
        total += entry.size;
        entries.push_back(entry);
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
    for (const Entry& entry : entries) {
        if (total <= kCacheLimit) break;
        const auto same = [&](const std::wstring& path) { return SamePath(path, entry.path.wstring()); };
        if (std::none_of(inUse.begin(), inUse.end(), same) && fs::remove(entry.path, ec)) total -= entry.size;
    }
}

void RemoveOptimized() {
    std::error_code ec;
    if (!CacheDir().empty()) fs::remove_all(CacheDir(), ec);
}

struct Optimizer::Shared {
    UniqueHandle go{CreateEventW(nullptr, TRUE, TRUE, nullptr)};  // Not set while paused.
    UniqueHandle group{CreateJobObjectW(nullptr, nullptr)};       // Ends the process with us.
    std::atomic<bool> stop = false;
    std::atomic<int> percent = 0;
};

namespace {

// Starts the process with only the two handles it needs.
UniqueHandle Launch(const OptimizeJob& job, HANDLE group, HANDLE go, HANDLE output) {
    HANDLE handles[] = {go, output};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> memory(size);
    const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return nullptr;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
    si.lpAttributeList = list;
    PROCESS_INFORMATION pi{};
    std::wstring command = L"\"" + ExePath() + L"\" --optimize \"" + job.path + L"\"";
    for (const LONGLONG value : {static_cast<LONGLONG>(job.screen.cx), static_cast<LONGLONG>(job.screen.cy),
                                 static_cast<LONGLONG>(job.power), reinterpret_cast<LONGLONG>(go),
                                 reinterpret_cast<LONGLONG>(output)}) {
        command += L" " + std::to_wstring(value);
    }
    const bool ok =
        UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr,
                                  nullptr) &&
        CreateProcessW(ExePath().c_str(), command.data(), nullptr, nullptr, TRUE,
                       EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr,
                       &si.StartupInfo, &pi);
    if (!ok) Log(L"Starting the optimizer failed: %lu", GetLastError());
    DeleteProcThreadAttributeList(list);
    if (!ok) return nullptr;
    if (!AssignProcessToJobObject(group, pi.hProcess)) Log(L"AssignProcessToJobObject failed: %lu", GetLastError());
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return UniqueHandle(pi.hProcess);
}

}  // namespace

Optimizer::Optimizer(HWND window, OptimizeJob job) : job_(std::move(job)), shared_(std::make_shared<Shared>()) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(shared_->group.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    std::thread([shared = shared_, job = job_, window] {
        const auto post = [&](Result result) {
            if (!shared->stop) PostMessageW(window, WM_APP_OPTIMIZED, static_cast<WPARAM>(result), 0);
        };
        const fs::path file = CacheFile(job);
        const std::wstring temp = file.wstring() + L".tmp.mp4";
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        HANDLE in = nullptr, out = nullptr, go = nullptr;
        Result result = Result::Failed;
        if (!file.empty() && CreatePipe(&in, &out, &inherit, 0) &&
            DuplicateHandle(GetCurrentProcess(), shared->go.get(), GetCurrentProcess(), &go, SYNCHRONIZE, TRUE, 0)) {
            const UniqueHandle process = Launch(job, shared->group.get(), go, out);
            CloseHandle(std::exchange(out, nullptr));  // So reading ends when the process does.
            if (shared->stop) TerminateJobObject(shared->group.get(), 1);
            BYTE percent = 0;
            DWORD read = 0, code = 0;
            while (process && ReadFile(in, &percent, 1, &read, nullptr) && read == 1) {
                shared->percent = percent;
                post(Result::Progress);
            }
            if (process) {
                WaitForSingleObject(process.get(), INFINITE);
                GetExitCodeProcess(process.get(), &code);
            }
            if (code == static_cast<DWORD>(Result::NotNeeded) + 10) result = Result::NotNeeded;
            if (code == static_cast<DWORD>(Result::Done) + 10) {
                if (MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    result = Result::Done;
                } else {
                    Log(L"Keeping the optimized copy failed: %lu", GetLastError());
                }
            }
        }
        for (HANDLE handle : {in, out, go}) {
            if (handle) CloseHandle(handle);
        }
        if (!file.empty() && result != Result::Done) DeleteFileW(temp.c_str());
        post(result);
    }).detach();
}

Optimizer::~Optimizer() {
    shared_->stop = true;
    TerminateJobObject(shared_->group.get(), 1);
}

int Optimizer::Percent() const { return shared_->percent; }

void Optimizer::SetPaused(bool paused) {
    if (paused) {
        ResetEvent(shared_->go.get());
    } else {
        SetEvent(shared_->go.get());
    }
}

int RunOptimizer(const std::vector<std::wstring>& arguments) {
    if (arguments.size() != 6) return 1;
    const auto number = [&](size_t i) { return wcstoll(arguments[i].c_str(), nullptr, 10); };
    const OptimizeJob job{arguments[0], {static_cast<LONG>(number(1)), static_cast<LONG>(number(2))},
                          static_cast<Power>(number(3))};
    const HANDLE go = reinterpret_cast<HANDLE>(number(4)), output = reinterpret_cast<HANDLE>(number(5));
    const fs::path file = CacheFile(job);
    if (file.empty() || !Ok(MFStartup(MF_VERSION, MFSTARTUP_LITE), L"MFStartup")) return 1;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    int last = -1;
    const auto result = Convert(
        job, file.wstring() + L".tmp.mp4", [&] { return WaitForSingleObject(go, INFINITE) == WAIT_OBJECT_0; },
        [&](int percent) {
            const BYTE value = static_cast<BYTE>(percent);
            DWORD written = 0;
            if (std::exchange(last, percent) != percent) WriteFile(output, &value, 1, &written, nullptr);
        });
    MFShutdown();
    return static_cast<int>(result) + 10;
}

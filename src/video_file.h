#pragma once
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include "util.h"

// Opens a video for reading only. Media Foundation takes no names beyond 260 characters,
// so those files are opened first and handed over as a stream.
inline HRESULT OpenVideo(const std::wstring& path, IMFAttributes* options, IMFSourceReader** reader) {
    const std::wstring name = LongPath(path);
    if (name == path) return MFCreateSourceReaderFromURL(path.c_str(), options, reader);
    ComPtr<IMFByteStream> stream;
    HRESULT hr = MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, name.c_str(),
                              &stream);
    if (FAILED(hr)) return hr;
    ComPtr<IMFAttributes> about;
    if (SUCCEEDED(stream.As(&about))) about->SetString(MF_BYTESTREAM_CONTENT_TYPE, L"video/mp4");
    return MFCreateSourceReaderFromByteStream(stream.Get(), options, reader);
}

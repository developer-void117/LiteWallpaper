#pragma once
#include <windows.h>

#include <memory>
#include <string>
#include <vector>

struct Thumbnail {
    std::wstring path;
    UINT width = 0;
    UINT height = 0;
    std::vector<BYTE> pixels;  // Premultiplied BGRA. Empty if there is no picture.
};

// Loads thumbnails on a background thread for as long as the object lives. Finished
// ones are kept in a size-limited folder on disk.
class ThumbnailLoader {
public:
    // Posts `message` to `window` whenever Take() has something new.
    ThumbnailLoader(HWND window, UINT message);
    ~ThumbnailLoader();  // Never waits for a slow file.

    void Load(std::vector<std::wstring> paths);
    std::vector<Thumbnail> Take();

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

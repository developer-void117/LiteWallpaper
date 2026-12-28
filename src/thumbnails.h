#pragma once
#include <windows.h>

#include <memory>
#include <string>
#include <vector>

struct Thumbnail {
    std::wstring path;
    bool tried = false;        // False while it waits to be loaded.
    bool large = false;        // For the preview rather than a card.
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

    // Replaces what is still waiting. `preview`, if any, is loaded first and at a larger size.
    void Load(const std::wstring& preview, std::vector<std::wstring> paths);
    std::vector<Thumbnail> Take();

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

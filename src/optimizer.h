#pragma once
#include <windows.h>

#include <memory>
#include <string>
#include <vector>

// How much quality to give up for lower usage.
enum class Power { Original, Balanced, Lowest };

struct OptimizeJob {
    std::wstring path;    // Only read, never changed.
    SIZE screen{};        // Width and height of the largest monitor showing it.
    Power power = Power::Balanced;
};

// A copy made earlier, or empty.
std::wstring FindOptimized(const OptimizeJob& job);
// Deletes the oldest copies above the size limit, except `inUse`.
void PruneOptimized(const std::vector<std::wstring>& inUse);
void RemoveOptimized();

// Makes a copy of a video that is no bigger than the screen, once, with the graphics card.
// The work happens in a second, short-lived copy of this app, because the video encoder
// would otherwise keep memory for as long as the wallpaper plays.
// Posts WM_APP_OPTIMIZED to `window` and stops when destroyed.
class Optimizer {
public:
    enum class Result { Progress, Done, NotNeeded, Failed };
    Optimizer(HWND window, OptimizeJob job);
    ~Optimizer();
    const OptimizeJob& Job() const { return job_; }
    int Percent() const;
    void SetPaused(bool paused);  // Waits while a game or other fullscreen window is open.

private:
    struct Shared;
    const OptimizeJob job_;
    std::shared_ptr<Shared> shared_;
};

// The other side: runs the process started by Optimizer with "--optimize".
int RunOptimizer(const std::vector<std::wstring>& arguments);

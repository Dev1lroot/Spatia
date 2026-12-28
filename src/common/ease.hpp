// Graphics eased by themselves (Settings > Video > Keep it smooth): when the graphics card can't keep up, or its memory
// runs short (as Strata's memory guard), what is drawn is made cheaper a step at a time, down to the barest; and richer
// again once there is time to spare. The player's settings stay as they set them: this only says what they are drawn as.
#pragma once
#include "common/store.hpp"
#include <string>

namespace spatia {

constexpr int EASE_STEPS = 9;
// What the settings are drawn as, eased by so many steps (0: as they are). dlss: NVIDIA's upscaler runs here: it comes
// before anything is taken out of the picture, being faster than real pixels and nearly as sharp. resolution: the
// world's size, of the picture's (1: all of it; DLSS says its own)
Settings eased(const Settings& s, int step, bool dlss, float& resolution);

bool memoryNow(int& freeMB, int& totalMB);   // the computer's own (false: not known)

class EaseControl {
public:
    // A frame drawn: how long since the one before, how long it may take, how long the graphics card worked on it (ms; 0:
    // not known). True: the step changed
    bool frame(double now, double frameMs, double budgetMs, double gpuMs);
    // The memory left and there is (MB; total 0 or less: not known), about once a second. True: the step changed
    bool memory(double now, int gpuFree, int gpuTotal, int ramFree, int ramTotal);
    void pause(double now) { quietUntil_ = now + 3, frames_ = late_ = 0, gpuSum_ = 0; }   // (loading, a window dragged: not the picture's fault)
    void reset(double now);
    int step() const { return step_ > memoryStep_ ? step_ : memoryStep_; }
    bool forMemory() const { return memoryStep_ > 0 && memoryStep_ >= step_; }

private:
    int step_ = 0, memoryStep_ = 0;
    int frames_ = 0, late_ = 0;
    double gpuSum_ = 0, since_ = 0, quietUntil_ = 0, easySince_ = -1, raisedAt_ = -1e9, wait_ = 10, memoryAt_ = -1e9;
};

} // namespace spatia

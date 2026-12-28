#include "common/ease.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace spatia {

Settings eased(const Settings& s, int step, bool dlss, float& resolution) {
    Settings e = s;
    resolution = 1;
    step = std::clamp(step, 0, EASE_STEPS);
    auto most = [](int& v, int m) { v = std::min(v, m); };
    if (step >= 1) {   // the picture drawn once, not four times over; upscaled where DLSS can
        if (dlss) e.antialias = std::max(e.antialias, 7);
        else if (e.antialias >= 2 && e.antialias <= 4) e.antialias = 5;
        else resolution = 0.9f;
    }
    if (step >= 2) e.ambientOcclusion = e.bloom = false, most(e.globalIllumination, 1), e.foveation = std::max(e.foveation, 2);
    if (step >= 3) {
        if (dlss) e.antialias = std::max(e.antialias, 8);
        else resolution = 0.8f;
    }
    if (step >= 4) most(e.shadows, 1), most(e.reflections, 1), most(e.mirrorQuality, 1), e.foveation = 3;
    if (step >= 5) {
        if (dlss) e.antialias = std::max(e.antialias, 9);
        else resolution = 0.7f;
    }
    if (step >= 6) e.globalIllumination = 0, e.softShadows = false, most(e.shadowDistance, 12);
    if (step >= 7) most(e.mirrorQuality, 0), e.reflections = 0, e.lighting = 0, e.avatarLights = false, most(e.textureQuality, 1);
    if (step >= 8) {   // (DLSS' ultra performance: a third of the picture each way)
        if (dlss) e.antialias = 10;
        else resolution = 0.6f, most(e.antialias, 1);
    }
    if (step >= 9) {   // the barest
        e.shadows = 0, e.fog = false, e.textureQuality = 0, e.anisotropy = 1;
        if (!dlss) resolution = 0.5f, e.antialias = 0;
    }
    return e;
}

bool memoryNow(int& freeMB, int& totalMB) {
#ifdef _WIN32
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return false;
    freeMB = int(ms.ullAvailPhys >> 20), totalMB = int(ms.ullTotalPhys >> 20);
#else
    freeMB = totalMB = 0;
    std::ifstream f("/proc/meminfo");
    std::string key, unit;
    long long kB = 0;
    while (f >> key >> kB && std::getline(f, unit)) {
        if (key == "MemTotal:") totalMB = int(kB / 1024);
        else if (key == "MemAvailable:") { freeMB = int(kB / 1024); break; }
    }
#endif
    return totalMB > 0;
}

void EaseControl::reset(double now) {
    step_ = memoryStep_ = 0, easySince_ = -1, raisedAt_ = memoryAt_ = -1e9, wait_ = 10;
    pause(now);
}

bool EaseControl::frame(double now, double frameMs, double budgetMs, double gpuMs) {
    if (!(frameMs > 0) || !(budgetMs > 0) || !std::isfinite(gpuMs)) return false;
    if (now < quietUntil_) return since_ = now, false;
    ++frames_, gpuSum_ += gpuMs;
    if (frameMs > budgetMs * 1.3) ++late_;
    if (now - since_ < 2 || frames_ < 20) return false;
    const double late = double(late_) / frames_, gpu = gpuSum_ / frames_;
    frames_ = late_ = 0, gpuSum_ = 0, since_ = now;
    // too slow, and it is the graphics card's doing (else a poorer picture wouldn't help)
    if (late > 0.15 && (gpu <= 0 || gpu > budgetMs * 0.8)) {
        easySince_ = -1;
        if (now - raisedAt_ < 20) wait_ = std::min(600.0, wait_ * 2);   // (made richer too soon: longer before the next try)
        if (step_ >= EASE_STEPS) return false;
        ++step_, quietUntil_ = now + 1.5;
        return true;
    }
    // time to spare for a while: a step back
    if (step_ > 0 && late < 0.05 && gpu > 0 && gpu < budgetMs * 0.6) {
        if (easySince_ < 0) easySince_ = now;
        if (now - easySince_ < wait_) return false;
        --step_, easySince_ = -1, raisedAt_ = now, quietUntil_ = now + 1.5;
        return true;
    }
    easySince_ = -1;
    return false;
}

bool EaseControl::memory(double now, int gpuFree, int gpuTotal, int ramFree, int ramTotal) {
    // short: under 5% of the graphics memory (or 200 MB), or under 4% of the memory (or 400 MB): as Strata's
    const bool gpu = gpuTotal > 0 && gpuFree < std::max(200, gpuTotal / 20), ram = ramTotal > 0 && ramFree < std::max(400, ramTotal / 25);
    if (gpu || ram) {
        if (now - memoryAt_ < 8 || step() >= EASE_STEPS) return false;   // (what the last step let go of takes a while to be free)
        memoryAt_ = now, memoryStep_ = std::min(EASE_STEPS, step() + 2);
        return true;
    }
    const bool plenty = (gpuTotal <= 0 || gpuFree > gpuTotal / 4) && (ramTotal <= 0 || ramFree > ramTotal / 8);
    if (memoryStep_ > 0 && plenty && now - memoryAt_ > 60) {
        memoryAt_ = now;
        const int was = step();
        --memoryStep_;
        return step() != was;
    }
    return false;
}

} // namespace spatia

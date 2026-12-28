// Dev aid (SPATIA_GPU_TIMES=1): how long the GPU takes over each part of a frame. gpuMark("level") ends a part: what
// was drawn since the mark before is its. Said every 2 seconds, in milliseconds a frame.
#pragma once
#include "engine/gl.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#ifdef SPATIA_VULKAN
#include "engine/vk/vkgl.hpp"
#endif

namespace spatia {

class GpuTimes {
public:
    static GpuTimes& get() {
        static GpuTimes t;
        return t;
    }
    void mark(const char* part) {
        if (!on_) return;
        Frame& f = frames_[cur_];
        if (f.used == f.q.size()) f.q.push_back(0), glGenQueries(1, &f.q.back()), f.part.emplace_back();
        glQueryCounter(f.q[f.used], GL_TIMESTAMP);
        f.part[f.used++] = part ? part : "";
#ifdef SPATIA_VULKAN
        if (vkgl::active()) vkgl::submit();   // (Animus hands in its own work: ours goes before it)
#endif
    }
    void frame(double now) {   // (a frame's start: the oldest one's times read, its queries used again)
        if (!on_) return;
        cur_ = (cur_ + 1) % FRAMES;
        Frame& f = frames_[cur_];
        uint64_t last = 0;
        for (size_t i = 0; i < f.used; ++i) {
            GLuint64 ready = 0, t = 0;
            glGetQueryObjectui64v(f.q[i], GL_QUERY_RESULT_AVAILABLE, &ready);
            if (!ready) break;
            glGetQueryObjectui64v(f.q[i], GL_QUERY_RESULT, &t);
            if (i && t > last) sum_[f.part[i]] += double(t - last) / 1e6;
            last = t;
        }
        n_ += f.used > 0, f.used = 0;
        if (now - told_ > 2 && n_) {
            double all = 0;
            std::string s;
            for (auto& [k, v] : sum_) {
                char b[96];
                std::snprintf(b, sizeof b, " %s %.2f", k.c_str(), v / n_);
                s += b, all += v / n_;
            }
            std::fprintf(stderr, "[gpu] %.2f ms:%s\n", all, s.c_str());
            sum_.clear(), n_ = 0, told_ = now;
        }
        mark(nullptr);
    }

private:
    static constexpr size_t FRAMES = 6;
    struct Frame {
        std::vector<GLuint> q;
        std::vector<std::string> part;
        size_t used = 0;
    } frames_[FRAMES];
    size_t cur_ = 0;
    std::map<std::string, double> sum_;
    int n_ = 0;
    double told_ = 0;
    const bool on_ = std::getenv("SPATIA_GPU_TIMES") != nullptr;
};

// How long the graphics card takes over a frame, start to end (two timestamps, read a few frames later: no waiting)
class GpuFrame {
public:
    void begin() {
        cur_ = (cur_ + 1) % FRAMES;
        Pair& p = q_[cur_];
        if (!p.q[0]) glGenQueries(2, p.q);
        if (p.used) {
            GLuint64 ready = 0, a = 0, b = 0;
            glGetQueryObjectui64v(p.q[1], GL_QUERY_RESULT_AVAILABLE, &ready);
            if (ready) {
                glGetQueryObjectui64v(p.q[0], GL_QUERY_RESULT, &a), glGetQueryObjectui64v(p.q[1], GL_QUERY_RESULT, &b);
                if (b > a) ms_ = double(b - a) / 1e6;
            }
        }
        p.used = false;
        glQueryCounter(p.q[0], GL_TIMESTAMP);
#ifdef SPATIA_VULKAN
        if (vkgl::active()) vkgl::submit();   // (before Animus' own work, which goes in by itself)
#endif
        open_ = true;
    }
    void end() {
        if (open_) glQueryCounter(q_[cur_].q[1], GL_TIMESTAMP), q_[cur_].used = true;
        open_ = false;
    }
    double ms() const { return ms_; }   // (the last one known; 0: none yet)

private:
    static constexpr int FRAMES = 6;
    struct Pair {
        GLuint q[2] = {0, 0};
        bool used = false;
    } q_[FRAMES];
    int cur_ = 0;
    bool open_ = false;
    double ms_ = 0;
};

inline void gpuMark(const char* part) { GpuTimes::get().mark(part); }

} // namespace spatia

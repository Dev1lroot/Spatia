#pragma once
// Screenshots and video recordings of what the window shows, written by a thread of their own so that the game
// doesn't wait on them.
//
// A recording is an AVI: Motion JPEG pictures (30 a second) and 16-bit stereo sound at 48 kHz (what the speakers
// play, and what the player says as it is sent), which every player and editor opens and nothing outside the game is
// needed to make, on Linux or Windows. A long one is split into parts of under 2 GB (AVI's old limit, which players
// still keep to): name.avi, name-2.avi ...
#include "engine/image.hpp"
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace spatia {

// an AVI being written: Motion JPEG and PCM (no indexes but the closing one; RIFF sizes put in at the end)
class AviWriter {
public:
    bool open(const std::string& path, int w, int h, int fps, int rate);
    void video(const std::vector<uint8_t>& jpeg);
    void audio(const int16_t* stereo, size_t frames);
    bool close();                    // (its index and its sizes written: false if it couldn't be)
    uint64_t bytes() const { return size_; }
    bool isOpen() const { return f_.is_open(); }

private:
    std::ofstream f_;
    std::string path_;
    int w_ = 0, h_ = 0, fps_ = 30, rate_ = 48000;
    uint64_t size_ = 0, moviAt_ = 0;   // (where 'movi' is: index offsets count from it)
    uint32_t frames_ = 0, samples_ = 0, maxChunk_ = 0;
    struct Entry { char id[4]; uint32_t flags, offset, size; };
    std::vector<Entry> index_;
    void chunk(const char* id, const void* data, uint32_t n);
    void put32(uint32_t v);
    void put16(uint16_t v);
    void putId(const char* id);
    void patch32(uint64_t at, uint32_t v);
};

class Recorder {
public:
    static constexpr int FPS = 30, RATE = 48000;
    ~Recorder();
    // a recording into this file (.avi), each picture w x h (what is given is scaled to it)
    bool start(const std::string& path, int w, int h, double now, std::string& error);
    void stop();                       // (finished by its thread: the file is whole a moment later)
    bool recording() const { return on_; }
    double seconds(double now) const { return on_ ? now - t0_ : 0; }
    const std::string& path() const { return path_; }
    // whether a picture is wanted now (its time has come)
    bool due(double now) const { return on_ && int64_t((now - t0_) * FPS) >= slots_; }
    // the picture now (as glReadPixels has it: bottom row first), and the sound since the last (heard: stereo,
    // said: mono). Missed pictures are this one again, so that the sound keeps its time
    void frame(Image&& bottomUp, std::vector<float>&& heard, std::vector<float>&& said, double now);
    // a screenshot (bottom row first) saved as a PNG
    void screenshot(Image&& bottomUp, const std::string& path);
    std::string error();               // what went wrong in writing, once ("" nothing)

private:
    struct Job {
        enum Kind { Frame, Shot, Stop } kind = Frame;
        std::shared_ptr<Image> img;   // (bottom row first)
        int repeat = 1;               // (the picture, this many times)
        std::vector<int16_t> sound;   // (repeat x RATE / FPS stereo frames)
        std::string path;
    };
    std::thread worker_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    bool quit_ = false, on_ = false;
    std::string path_, error_;
    int w_ = 0, h_ = 0;
    double t0_ = 0;
    int64_t slots_ = 0;
    std::vector<float> heard_, said_;   // (what isn't yet in a picture's time)
    void run();
    void post(Job&& j);
};

} // namespace spatia

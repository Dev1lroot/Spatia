#include "client/recorder.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace spatia {

// ---- AVI ----

void AviWriter::put32(uint32_t v) {
    const uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    f_.write(reinterpret_cast<const char*>(b), 4), size_ += 4;
}
void AviWriter::put16(uint16_t v) {
    const uint8_t b[2] = {uint8_t(v), uint8_t(v >> 8)};
    f_.write(reinterpret_cast<const char*>(b), 2), size_ += 2;
}
void AviWriter::putId(const char* id) { f_.write(id, 4), size_ += 4; }
void AviWriter::patch32(uint64_t at, uint32_t v) {
    const uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    f_.seekp(std::streamoff(at));
    f_.write(reinterpret_cast<const char*>(b), 4);
}

// (the header's sizes and counts are put in by close(): their places)
namespace {
constexpr uint64_t RIFF_SIZE = 4, AVIH_FRAMES = 48, VIDS_LENGTH = 140, AUDS_LENGTH = 264, MOVI_SIZE = 318;
}

bool AviWriter::open(const std::string& path, int w, int h, int fps, int rate) {
    f_.open(path, std::ios::binary | std::ios::trunc);
    if (!f_) return false;
    path_ = path, w_ = w, h_ = h, fps_ = fps, rate_ = rate;
    size_ = 0, frames_ = samples_ = maxChunk_ = 0, index_.clear();
    putId("RIFF"), put32(0), putId("AVI ");
    putId("LIST"), put32(4 + 64 + 12 + 64 + 48 + 12 + 64 + 26), putId("hdrl");   // (294)
    // the main header
    putId("avih"), put32(56);
    put32(uint32_t(1000000 / fps)), put32(0), put32(0), put32(0x10);   // (µs a picture, -, -, has an index)
    put32(0), put32(0), put32(2), put32(1 << 20);                      // (pictures: later; streams: 2)
    put32(uint32_t(w)), put32(uint32_t(h)), put32(0), put32(0), put32(0), put32(0);
    // the pictures
    putId("LIST"), put32(4 + 64 + 48), putId("strl");
    putId("strh"), put32(56), putId("vids"), putId("MJPG");
    put32(0), put16(0), put16(0), put32(0), put32(1), put32(uint32_t(fps)), put32(0), put32(0);   // (length: later)
    put32(1 << 20), put32(uint32_t(-1)), put32(0), put16(0), put16(0), put16(uint16_t(w)), put16(uint16_t(h));
    putId("strf"), put32(40);
    put32(40), put32(uint32_t(w)), put32(uint32_t(h)), put16(1), put16(24), putId("MJPG"), put32(uint32_t(w * h * 3));
    put32(0), put32(0), put32(0), put32(0);
    // the sound: 16-bit stereo PCM
    putId("LIST"), put32(4 + 64 + 26), putId("strl");
    putId("strh"), put32(56), putId("auds"), put32(0);
    put32(0), put16(0), put16(0), put32(0), put32(4), put32(uint32_t(rate * 4)), put32(0), put32(0);   // (length: later)
    put32(uint32_t(rate)), put32(uint32_t(-1)), put32(4), put16(0), put16(0), put16(0), put16(0);
    putId("strf"), put32(18);
    put16(1), put16(2), put32(uint32_t(rate)), put32(uint32_t(rate * 4)), put16(4), put16(16), put16(0);
    // the data
    putId("LIST"), put32(0), putId("movi");
    moviAt_ = size_ - 4;
    return bool(f_);
}

void AviWriter::chunk(const char* id, const void* data, uint32_t n) {
    Entry e;
    std::memcpy(e.id, id, 4);
    e.flags = id[2] == 'd' ? 0x10 : 0;   // (every picture a key frame)
    e.offset = uint32_t(size_ - moviAt_), e.size = n;
    index_.push_back(e);
    putId(id), put32(n);
    f_.write(static_cast<const char*>(data), std::streamsize(n)), size_ += n;
    if (n & 1) f_.put(0), ++size_;
    maxChunk_ = std::max(maxChunk_, n);
}

void AviWriter::video(const std::vector<uint8_t>& jpeg) {
    chunk("00dc", jpeg.data(), uint32_t(jpeg.size()));
    ++frames_;
}

void AviWriter::audio(const int16_t* stereo, size_t frames) {
    if (!frames) return;
    // (little-endian on every machine the game runs on)
    chunk("01wb", stereo, uint32_t(frames * 4));
    samples_ += uint32_t(frames);
}

bool AviWriter::close() {
    if (!f_.is_open()) return false;
    const uint64_t moviEnd = size_;
    putId("idx1"), put32(uint32_t(index_.size() * 16));
    for (const Entry& e : index_) putId(e.id), put32(e.flags), put32(e.offset), put32(e.size);
    patch32(RIFF_SIZE, uint32_t(size_ - 8));
    patch32(AVIH_FRAMES, frames_);
    patch32(VIDS_LENGTH, frames_);
    patch32(AUDS_LENGTH, samples_);
    patch32(MOVI_SIZE, uint32_t(moviEnd - MOVI_SIZE - 4));
    const bool ok = bool(f_);
    f_.close();
    return ok;
}

// ---- the recorder ----

namespace {
// a picture turned the right way up and scaled to w x h (nearest: its own thread, and fast)
Image upright(const Image& in, int w, int h) {
    Image out;
    out.w = w, out.h = h;
    out.rgba.resize(size_t(w) * size_t(h) * 4);
    if (in.w <= 0 || in.h <= 0) return out;
    for (int y = 0; y < h; ++y) {
        const int sy = in.h - 1 - std::min(in.h - 1, int(int64_t(y) * in.h / h));
        const uint8_t* row = in.rgba.data() + size_t(sy) * size_t(in.w) * 4;
        uint8_t* o = out.px(0, y);
        if (w == in.w) {
            std::memcpy(o, row, size_t(w) * 4);
            continue;
        }
        for (int x = 0; x < w; ++x) std::memcpy(o + size_t(x) * 4, row + size_t(int(int64_t(x) * in.w / w)) * 4, 4);
    }
    for (size_t i = 3; i < out.rgba.size(); i += 4) out.rgba[i] = 255;
    return out;
}
std::string partPath(const std::string& path, int part) {
    if (part <= 1) return path;
    const size_t dot = path.rfind('.');
    return dot == std::string::npos ? path + "-" + std::to_string(part) : path.substr(0, dot) + "-" + std::to_string(part) + path.substr(dot);
}
} // namespace

Recorder::~Recorder() {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (on_) jobs_.push_back(Job{Job::Stop, nullptr, 0, {}, {}});
        on_ = false, quit_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void Recorder::post(Job&& j) {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
        // (behind: a picture not yet written is shown longer instead, its sound kept)
        if (j.kind == Job::Frame && jobs_.size() >= 6 && jobs_.back().kind == Job::Frame) {
            Job& last = jobs_.back();
            last.repeat += j.repeat;
            last.sound.insert(last.sound.end(), j.sound.begin(), j.sound.end());
        } else {
            jobs_.push_back(std::move(j));
        }
    }
    cv_.notify_all();
}

bool Recorder::start(const std::string& path, int w, int h, double now, std::string& error) {
    if (on_) return true;
    w &= ~15, h &= ~7;   // (as JPEG and most players like them)
    if (w < 16 || h < 16) return error = "the window is too small to record", false;
    {
        std::ofstream probe(path, std::ios::binary);
        if (!probe) return error = "can't write " + path, false;
    }
    path_ = path, w_ = w, h_ = h, t0_ = now, slots_ = 0, on_ = true;
    heard_.clear(), said_.clear();
    Job j;
    j.kind = Job::Frame, j.repeat = 0, j.path = path;   // (repeat 0, a path: begins the file)
    post(std::move(j));
    return true;
}

void Recorder::stop() {
    if (!on_) return;
    on_ = false;
    post(Job{Job::Stop, nullptr, 0, {}, {}});
}

void Recorder::frame(Image&& img, std::vector<float>&& heard, std::vector<float>&& said, double now) {
    if (!on_) return;
    heard_.insert(heard_.end(), heard.begin(), heard.end());
    said_.insert(said_.end(), said.begin(), said.end());
    const int64_t slotNow = int64_t((now - t0_) * FPS) + 1;
    const int repeat = int(std::clamp<int64_t>(slotNow - slots_, 1, FPS * 2));
    slots_ += repeat;
    // the sound for those pictures' time: what came, mixed; short of it, silence; far more than it, the oldest dropped
    const size_t per = RATE / FPS, want = per * size_t(repeat);
    const size_t keep = RATE / 5;   // (a fifth of a second behind at most)
    if (heard_.size() / 2 > want + keep) heard_.erase(heard_.begin(), heard_.end() - long((want + keep) * 2));
    if (said_.size() > want + keep) said_.erase(said_.begin(), said_.end() - long(want + keep));
    Job j;
    j.kind = Job::Frame, j.repeat = repeat;
    j.img = std::make_shared<Image>(std::move(img));
    j.sound.resize(want * 2);
    const size_t nh = std::min(want, heard_.size() / 2), ns = std::min(want, said_.size());
    for (size_t i = 0; i < want; ++i) {
        const float s = i < ns ? said_[i] : 0.0f;
        const float l = (i < nh ? heard_[i * 2] : 0.0f) + s, r = (i < nh ? heard_[i * 2 + 1] : 0.0f) + s;
        j.sound[i * 2] = int16_t(std::lround(std::clamp(l, -1.0f, 1.0f) * 32767));
        j.sound[i * 2 + 1] = int16_t(std::lround(std::clamp(r, -1.0f, 1.0f) * 32767));
    }
    heard_.erase(heard_.begin(), heard_.begin() + long(nh * 2));
    said_.erase(said_.begin(), said_.begin() + long(ns));
    post(std::move(j));
}

void Recorder::screenshot(Image&& img, const std::string& path) {
    Job j;
    j.kind = Job::Shot, j.path = path;
    j.img = std::make_shared<Image>(std::move(img));
    post(std::move(j));
}

std::string Recorder::error() {
    std::lock_guard<std::mutex> lock(m_);
    std::string e;
    e.swap(error_);
    return e;
}

void Recorder::run() {
    AviWriter avi;
    std::string base;
    int part = 1, w = 0, h = 0;
    std::vector<uint8_t> jpeg;
    auto fail = [&](const std::string& e) {
        std::lock_guard<std::mutex> lock(m_);
        error_ = e;
    };
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lock(m_);
            cv_.wait(lock, [&] { return quit_ || !jobs_.empty(); });
            if (jobs_.empty()) {
                if (avi.isOpen()) avi.close();
                return;
            }
            j = std::move(jobs_.front());
            jobs_.pop_front();
            if (j.kind == Job::Frame && j.repeat == 0) w = w_, h = h_;
        }
        if (j.kind == Job::Shot) {
            Image up = upright(*j.img, j.img->w, j.img->h);
            if (!savePng(j.path, up)) fail("can't save " + j.path);
            continue;
        }
        if (j.kind == Job::Stop) {
            if (avi.isOpen() && !avi.close()) fail("can't finish " + partPath(base, part));
            continue;
        }
        if (j.repeat == 0) {   // (a new recording)
            if (avi.isOpen()) avi.close();
            base = j.path, part = 1;
            if (!avi.open(base, w, h, FPS, RATE)) fail("can't write " + base);
            continue;
        }
        if (!avi.isOpen()) continue;
        if (avi.bytes() > 1800ull << 20) {   // (near AVI's 2 GB: on in the next part)
            avi.close();
            if (!avi.open(partPath(base, ++part), w, h, FPS, RATE)) {
                fail("can't write " + partPath(base, part));
                continue;
            }
        }
        if (!encodeJpg(upright(*j.img, w, h), 85, jpeg)) continue;
        const size_t per = RATE / FPS;
        for (int k = 0; k < j.repeat; ++k) {
            avi.video(jpeg);
            if (j.sound.size() >= (size_t(k) + 1) * per * 2) avi.audio(j.sound.data() + size_t(k) * per * 2, per);
        }
    }
}

} // namespace spatia

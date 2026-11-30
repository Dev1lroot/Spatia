#pragma once
// Lipsync: the microphone's sound, a few times a second's worth each frame, turned into how much of each of the 15
// visemes (model.hpp: sil PP FF TH DD kk CH SS nn RR aa E ih oh ou) the mouth shows. No speech recognition: how loud
// it is, how noisy (fricatives: s, f, ch), and where its energy lies (the vowels' first and second formants: a open,
// e and i spread, o and u rounded). Smoothed: quick to open, slower to close, so the mouth moves as speech does.
// The player's own pose carries the result, so everyone sees the same mouth.
#include "common/model.hpp"
#include <array>
#include <vector>

namespace spatia {

class Lipsync {
public:
    // samples: the last ~20 ms at 48 kHz; dt: since the last call. Returns the weights (0..1).
    const std::array<float, VISEME_COUNT>& update(const std::vector<float>& samples, float dt);
    const std::array<float, VISEME_COUNT>& weights() const { return w_; }
    float loudness() const { return loud_; }   // 0..1
    void force(int viseme, float w) { if (viseme >= 0 && viseme < VISEME_COUNT) w_[size_t(viseme)] = w; }   // (dev aid)

private:
    std::array<float, VISEME_COUNT> w_{};
    float loud_ = 0, quietFor_ = 1;
};

} // namespace spatia

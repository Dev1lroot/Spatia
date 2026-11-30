#include "client/lipsync.hpp"
#include <algorithm>
#include <cmath>

namespace spatia {

namespace {
constexpr float RATE = 48000;
// the energy at a frequency (Goertzel), the samples windowed
float band(const std::vector<float>& x, float f0, float f1) {
    float sum = 0;
    const int steps = 4;
    for (int k = 0; k < steps; ++k) {
        const float f = f0 + (f1 - f0) * (float(k) + 0.5f) / steps;
        const float c = 2 * std::cos(2 * float(M_PI) * f / RATE);
        float s1 = 0, s2 = 0;
        const size_t n = x.size();
        for (size_t i = 0; i < n; ++i) {
            const float win = 0.5f - 0.5f * std::cos(2 * float(M_PI) * float(i) / float(n));
            const float s0 = x[i] * win + c * s1 - s2;
            s2 = s1, s1 = s0;
        }
        sum += s1 * s1 + s2 * s2 - c * s1 * s2;
    }
    return sum / steps;
}
} // namespace

const std::array<float, VISEME_COUNT>& Lipsync::update(const std::vector<float>& x, float dt) {
    std::array<float, VISEME_COUNT> target{};
    double e = 0;
    int zc = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        e += double(x[i]) * x[i];
        if (i && (x[i] >= 0) != (x[i - 1] >= 0)) ++zc;
    }
    const float rms = x.empty() ? 0 : float(std::sqrt(e / double(x.size())));
    const float db = 20 * std::log10(rms + 1e-6f);
    const float loud = std::clamp((db + 50) / 30, 0.0f, 1.0f);   // -50 dB silent .. -20 dB full
    const float zcr = x.size() > 1 ? float(zc) / float(x.size()) : 0;
    if (loud < 0.05f || x.size() < 256) {
        target[V_SIL] = 1;
        quietFor_ += dt;
    } else {
        // the spectrum, a bin each step (the window's own resolution) up to 4 kHz; and the noise above it
        const float step = RATE / float(x.size());
        std::vector<float> spec;
        for (float f = 100; f < 4000; f += step) spec.push_back(band(x, f, f));
        const float hi = band(x, 4500, 7500) * 8;   // (wide: as if summed over its bins)
        auto bin = [&](float f) { return std::clamp(int((f - 100) / step), 0, int(spec.size()) - 1); };
        float low = 0, mid = 0;
        for (int k = 0; k < int(spec.size()); ++k) (k < bin(1000) ? low : mid) += spec[size_t(k)];
        const float tot = low + mid + hi + 1e-12f;
        const float noisy = std::clamp((zcr - 0.08f) / 0.15f, 0.0f, 1.0f) * std::clamp(hi / tot * 3, 0.0f, 1.0f);
        const float voiced = 1 - noisy;
        if (noisy > 0.05f) {
            const float hiShare = hi / tot;
            target[V_SS] = noisy * std::clamp((hiShare - 0.4f) * 2.5f, 0.0f, 1.0f);
            target[V_CH] = noisy * std::clamp(1 - std::fabs(hiShare - 0.35f) * 4, 0.0f, 1.0f);
            target[V_FF] = noisy * std::clamp((0.35f - hiShare) * 3, 0.0f, 1.0f) + noisy * 0.2f;
            target[V_TH] = noisy * 0.15f;
        }
        // the formants: F1 the strongest between 250 and 1000 Hz, F2 the strongest from 200 Hz above it to 3 kHz
        int k1 = bin(250);
        for (int k = bin(250); k <= bin(1000); ++k)
            if (spec[size_t(k)] > spec[size_t(k1)]) k1 = k;
        const float F1 = 100 + float(k1) * step;
        int k2 = bin(F1 + 200);
        for (int k = bin(F1 + 200); k <= bin(3000); ++k)
            if (spec[size_t(k)] > spec[size_t(k2)]) k2 = k;
        const float F2 = 100 + float(k2) * step;
        // the vowels nearest on the vowel chart (F1 how open, F2 how far forward)
        struct Proto { int v; float f1, f2; };
        static const Proto P[] = {{V_AA, 750, 1250}, {V_E, 520, 1850}, {V_IH, 330, 2250}, {V_OH, 520, 900}, {V_OU, 340, 780}};
        float sum = 0, w[5];
        for (int k = 0; k < 5; ++k) {
            const float d1 = (F1 - P[k].f1) / 180, d2 = (F2 - P[k].f2) / 450;
            w[k] = std::exp(-(d1 * d1 + d2 * d2));
            sum += w[k];
        }
        for (int k = 0; k < 5; ++k) target[size_t(P[k].v)] = voiced * (sum > 1e-6f ? w[k] / sum : 0);
        // hummed (m, n): nearly all of it low, nothing at F2
        target[V_NN] = voiced * std::clamp((low / tot - 0.85f) * 5, 0.0f, 0.6f);
        // a sound after quiet starts closed: p, b, m
        if (quietFor_ > 0.12f) target[V_PP] = 0.8f;
        quietFor_ = 0;
        for (int v = 1; v < VISEME_COUNT; ++v) target[size_t(v)] = std::min(1.0f, target[size_t(v)] * (0.35f + 0.9f * loud));
    }
    // quick to open, slower to close
    for (int v = 0; v < VISEME_COUNT; ++v) {
        const float k = target[size_t(v)] > w_[size_t(v)] ? std::min(1.0f, dt * 28) : std::min(1.0f, dt * 12);
        w_[size_t(v)] += (target[size_t(v)] - w_[size_t(v)]) * k;
    }
    loud_ += (loud - loud_) * std::min(1.0f, dt * 20);
    return w_;
}

} // namespace spatia

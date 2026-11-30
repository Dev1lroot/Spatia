#include "engine/voice.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
// (miniaudio's implementation: miniaudio.cpp; its header here, as it is configured there)
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "miniaudio.h"
#include <opus.h>
#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>
#include <array>

namespace spatia {

namespace {
constexpr int RATE = 48000;
constexpr int FRAME = 960;                 // 20 ms: one Opus packet
constexpr size_t START = RATE * 60 / 1000; // a speaker starts playing with 60 ms buffered (smooths the network's jitter)
constexpr size_t MAX_HELD = RATE * 400 / 1000;   // and never more than 400 ms behind (the rest is dropped)
constexpr size_t PREROLL = RATE * 100 / 1000;    // what was said just before the microphone opened, sent with it
constexpr int ECHO_TAIL = RATE * 300 / 1000;     // the longest echo cancelled (a room's, and the devices' delay)
constexpr size_t REF_MAX = RATE * 250 / 1000;    // what the speakers played is kept at most this far ahead of the microphone

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
}

struct Voice::Impl {
    ma_context ctx{};
    bool ctxOk = false;
    ma_device capture{}, playback{};
    bool captureOn = false, playbackOn = false;
    std::string inName, outName;
    // a device that wouldn't open is tried again only after a while (or another one chosen): the game asks every
    // frame, and each try opens a connection to the sound system
    std::chrono::steady_clock::time_point inRetry{}, outRetry{};
    std::string inFailed, outFailed;
    static bool waiting(std::chrono::steady_clock::time_point& retry, const std::string& failed, const std::string& device) {
        return failed == device && std::chrono::steady_clock::now() < retry;
    }
    static void failedNow(std::chrono::steady_clock::time_point& retry, std::string& failed, const std::string& device) {
        failed = device, retry = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }

    // the microphone: what the capture thread has heard, for the game to code
    std::mutex capMutex;
    std::vector<float> captured;
    float levelDb = -90;
    OpusEncoder* enc = nullptr;
    std::vector<float> pending;   // (less than a packet's worth, waiting for the rest)
    // the cleaning: SpeexDSP's echo canceller and preprocessor, the equaliser's filters, the gate
    SpeexEchoState* echo = nullptr;
    SpeexPreprocessState* pre = nullptr;
    bool wasVoice = false;   // (the voice test's last answer: a voice goes on while less sure)
    struct Biquad {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        float run(float x) {
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    Biquad eq[5];
    float eqSet[5] = {0, 0, 0, 0, 0};
    Biquad lowCut, highCut;                        // (voice only: below 100 Hz, above 7.5 kHz, taken out)
    float coupling = -10;                          // how loud the speakers reach the microphone (dB, learnt; it starts careful)
    bool echoHeld = false;
    double heldUntil = 0;
    double gateUntil = 0;
    bool gate = false;
    float voiceDb = -90, outDb = -90;
    std::array<float, 32> bands{};
    std::deque<float> cleaned;                    // (the gated, cleaned voice: lipsync)
    std::deque<std::vector<float>> preroll;       // (frames just before the gate opened: sent with it)
    std::vector<std::vector<uint8_t>> packets;
    std::deque<float> played;                     // (what the speakers played, mono: the echo's reference)

    // the speakers: each one's sound to play, and how loud in each ear
    struct Speaker {
        OpusDecoder* dec = nullptr;
        std::deque<float> pcm;
        bool playing = false;   // (has enough buffered: plays until it runs dry, then waits to have enough again)
        float left = 0, right = 0;
        double heard = 0;
    };
    std::mutex playMutex;
    std::mutex tapMutex;   // (a recording's: what was heard, what was said)
    bool tapOn = false;
    std::vector<float> tapHeard, tapSaid;
    std::map<uint32_t, Speaker> speakers;
    float outGain = 1;

    static void onCapture(ma_device* d, void*, const void* in, ma_uint32 frames) {
        Impl& v = *static_cast<Impl*>(d->pUserData);
        const float* s = static_cast<const float*>(in);
        double sum = 0;
        for (ma_uint32 i = 0; i < frames; ++i) sum += double(s[i]) * s[i];
        std::lock_guard<std::mutex> lock(v.capMutex);
        const float db = frames ? float(10 * std::log10(sum / frames + 1e-9)) : -90.0f;
        v.levelDb = std::max(db, v.levelDb - 1.5f);   // (falls back slowly, for the meter)
        v.captured.insert(v.captured.end(), s, s + frames);
        if (v.captured.size() > size_t(RATE)) v.captured.erase(v.captured.begin(), v.captured.end() - RATE);   // (a second at most)
    }
    static void onPlayback(ma_device* d, void* out, const void*, ma_uint32 frames) {
        Impl& v = *static_cast<Impl*>(d->pUserData);
        float* o = static_cast<float*>(out);
        std::memset(o, 0, sizeof(float) * frames * 2);
        std::lock_guard<std::mutex> lock(v.playMutex);
        for (auto& [id, sp] : v.speakers) {
            if (!sp.playing && sp.pcm.size() >= START) sp.playing = true;
            if (!sp.playing) continue;
            const float l = sp.left * v.outGain, r = sp.right * v.outGain;
            ma_uint32 i = 0;
            for (; i < frames && !sp.pcm.empty(); ++i) {
                const float x = sp.pcm.front();
                sp.pcm.pop_front();
                o[i * 2] += x * l, o[i * 2 + 1] += x * r;
            }
            if (sp.pcm.empty()) sp.playing = false;   // (ran dry: wait for enough again)
        }
        double sum = 0;
        for (ma_uint32 i = 0; i < frames * 2; ++i) o[i] = std::clamp(o[i], -1.0f, 1.0f), sum += double(o[i]) * o[i];
        for (ma_uint32 i = 0; i < frames; ++i) v.played.push_back((o[i * 2] + o[i * 2 + 1]) * 0.5f);
        {
            std::lock_guard<std::mutex> tl(v.tapMutex);
            if (v.tapOn && v.tapHeard.size() < size_t(RATE) * 2 * 4) v.tapHeard.insert(v.tapHeard.end(), o, o + frames * 2);
        }
        while (v.played.size() > size_t(RATE)) v.played.pop_front();
        const float db = frames ? float(10 * std::log10(sum / (frames * 2) + 1e-9)) : -90.0f;
        v.outDb = std::max(db, v.outDb - 1.5f);
    }

    bool findDevice(ma_device_type type, const std::string& name, ma_device_id& id) {
        ma_device_info *play = nullptr, *cap = nullptr;
        ma_uint32 np = 0, nc = 0;
        if (name.empty() || ma_context_get_devices(&ctx, &play, &np, &cap, &nc) != MA_SUCCESS) return false;
        const ma_device_info* list = type == ma_device_type_capture ? cap : play;
        const ma_uint32 n = type == ma_device_type_capture ? nc : np;
        for (ma_uint32 i = 0; i < n; ++i)
            if (name == list[i].name) {
                id = list[i].id;
                return true;
            }
        return false;
    }
    std::vector<std::string> names(bool input) {
        std::vector<std::string> out{""};
        ma_device_info *play = nullptr, *cap = nullptr;
        ma_uint32 np = 0, nc = 0;
        if (!ctxOk || ma_context_get_devices(&ctx, &play, &np, &cap, &nc) != MA_SUCCESS) return out;
        for (ma_uint32 i = 0; i < (input ? nc : np); ++i) out.push_back((input ? cap : play)[i].name);
        return out;
    }
};

Voice::Voice() : impl_(std::make_unique<Impl>()) {}

Voice::~Voice() {
    setInput(false, "");
    setOutput(false, "");
    if (impl_->enc) opus_encoder_destroy(impl_->enc);
    if (impl_->pre) speex_preprocess_state_destroy(impl_->pre);
    if (impl_->echo) speex_echo_state_destroy(impl_->echo);
    for (auto& [id, sp] : impl_->speakers)
        if (sp.dec) opus_decoder_destroy(sp.dec);
    if (impl_->ctxOk) ma_context_uninit(&impl_->ctx);
}

bool Voice::init(std::string& error) {
    Impl& v = *impl_;
    if (v.ctxOk) return true;
    if (ma_context_init(nullptr, 0, nullptr, &v.ctx) != MA_SUCCESS) {
        error = "no sound system found";
        return false;
    }
    v.ctxOk = true;
    int err = 0;
    v.enc = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &err);
    if (!v.enc) {
        error = "the voice coder wouldn't start";
        return false;
    }
    opus_encoder_ctl(v.enc, OPUS_SET_BITRATE(24000));
    v.echo = speex_echo_state_init(FRAME, ECHO_TAIL);
    int rate = RATE;
    speex_echo_ctl(v.echo, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
    v.pre = speex_preprocess_state_init(FRAME, RATE);
    speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_SET_ECHO_STATE, v.echo);
    auto pass = [](Impl::Biquad& q, float hz, bool high) {   // (Butterworth: Q 0.707)
        const float w = 2 * float(M_PI) * hz / RATE, alpha = std::sin(w) / (2 * 0.7071f), c = std::cos(w), a0 = 1 + alpha;
        if (high) q.b0 = (1 + c) / 2 / a0, q.b1 = -(1 + c) / a0, q.b2 = (1 + c) / 2 / a0;
        else q.b0 = (1 - c) / 2 / a0, q.b1 = (1 - c) / a0, q.b2 = (1 - c) / 2 / a0;
        q.a1 = -2 * c / a0, q.a2 = (1 - alpha) / a0;
    };
    pass(v.lowCut, 100, true), pass(v.highCut, 7500, false);
    return true;
}

bool Voice::ready() const { return impl_->ctxOk && impl_->enc; }
std::vector<std::string> Voice::inputs() { return impl_->names(true); }
std::vector<std::string> Voice::outputs() { return impl_->names(false); }

void Voice::setInput(bool open, const std::string& device) {
    Impl& v = *impl_;
    if (v.captureOn && (!open || device != v.inName)) {
        ma_device_uninit(&v.capture);
        v.captureOn = false;
        std::lock_guard<std::mutex> lock(v.capMutex);
        v.captured.clear(), v.levelDb = -90;
    }
    if (!open || v.captureOn || !v.ctxOk || Impl::waiting(v.inRetry, v.inFailed, device)) return;
    ma_device_config cfg = ma_device_config_init(ma_device_type_capture);
    ma_device_id id;
    cfg.capture.pDeviceID = v.findDevice(ma_device_type_capture, device, id) ? &id : nullptr;
    cfg.capture.format = ma_format_f32;
    cfg.capture.channels = 1;
    cfg.sampleRate = RATE;
    cfg.dataCallback = Impl::onCapture;
    cfg.pUserData = &v;
    v.inName = device;
    if (ma_device_init(&v.ctx, &cfg, &v.capture) != MA_SUCCESS) {
        inputError = "the microphone wouldn't open";
        Impl::failedNow(v.inRetry, v.inFailed, device);
        return;
    }
    if (ma_device_start(&v.capture) != MA_SUCCESS) {
        ma_device_uninit(&v.capture);
        inputError = "the microphone wouldn't start";
        Impl::failedNow(v.inRetry, v.inFailed, device);
        return;
    }
    v.inFailed.clear();
    inputError.clear();
    v.captureOn = true;
}

void Voice::setOutput(bool open, const std::string& device) {
    Impl& v = *impl_;
    if (v.playbackOn && (!open || device != v.outName)) {
        ma_device_uninit(&v.playback);
        v.playbackOn = false;
    }
    if (!open || v.playbackOn || !v.ctxOk || Impl::waiting(v.outRetry, v.outFailed, device)) return;
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    ma_device_id id;
    cfg.playback.pDeviceID = v.findDevice(ma_device_type_playback, device, id) ? &id : nullptr;
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = RATE;
    cfg.dataCallback = Impl::onPlayback;
    cfg.pUserData = &v;
    v.outName = device;
    if (ma_device_init(&v.ctx, &cfg, &v.playback) != MA_SUCCESS) {
        outputError = "the speakers wouldn't open";
        Impl::failedNow(v.outRetry, v.outFailed, device);
        return;
    }
    if (ma_device_start(&v.playback) != MA_SUCCESS) {   // (opened but not started: closed again, or it stays open,
        ma_device_uninit(&v.playback);                  // its connection to the sound system with it, every try)
        outputError = "the speakers wouldn't start";
        Impl::failedNow(v.outRetry, v.outFailed, device);
        return;
    }
    v.outFailed.clear();
    outputError.clear();
    v.playbackOn = true;
}

void Voice::transmit(bool on) { transmitting_ = on; }

void Voice::process() {
    Impl& v = *impl_;
    {
        std::lock_guard<std::mutex> lock(v.capMutex);
        v.pending.insert(v.pending.end(), v.captured.begin(), v.captured.end());
        v.captured.clear();
    }
    if (!v.pre || !v.echo) return;
    const Processing& p = processing;
    // the settings, where they changed
    // (Speex's own VAD is never switched on: it warns that it is "a hack" each time it is set. The voice test is
    //  made here from the speech probability Speex reckons anyway, as its VAD would make it: below)
    int on = p.denoise, agc = p.agc, noise = std::clamp(p.noiseDb, -60, -5);
    speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_SET_DENOISE, &on);
    speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noise);
    speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_SET_AGC, &agc);
    // what is left of the echo after cancelling: suppressed (hard, guarding), and how sure the voice test must be
    int sup = p.echoGuard ? -60 : -40, supActive = p.echoGuard ? -45 : -15;
    int probStart = p.voiceOnly ? 80 : 35, probGo = p.voiceOnly ? 60 : 20;
    speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &sup);
    speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &supActive);
    for (int b = 0; b < 5; ++b) {   // (peaking filters, Q 1)
        if (v.eqSet[b] == p.eq[b]) continue;
        v.eqSet[b] = p.eq[b];
        const float A = std::pow(10.0f, std::clamp(p.eq[b], -12.0f, 12.0f) / 40), w = 2 * float(M_PI) * EQ_HZ[b] / RATE;
        const float alpha = std::sin(w) / 2, c = std::cos(w), a0 = 1 + alpha / A;
        Impl::Biquad& q = v.eq[b];
        q.b0 = (1 + alpha * A) / a0, q.b1 = -2 * c / a0, q.b2 = (1 - alpha * A) / a0, q.a1 = -2 * c / a0, q.a2 = (1 - alpha / A) / a0;
    }
    size_t at = 0;
    for (; at + FRAME <= v.pending.size(); at += FRAME) {
        int16_t raw[FRAME], ref[FRAME], clean[FRAME];
        for (int i = 0; i < FRAME; ++i) raw[i] = int16_t(std::clamp(v.pending[at + size_t(i)] * micGain, -1.0f, 1.0f) * 32767);
        // 1. the echo: what the speakers played, taken out of what the microphone heard. The two are kept in step (a
        //    frame of each, always), never more than REF_MAX apart, so that the echo is within what is cancelled
        bool echoed = false;
        {
            std::lock_guard<std::mutex> lock(v.playMutex);
            while (v.played.size() > REF_MAX + size_t(FRAME)) v.played.pop_front();
            if (v.played.size() >= size_t(FRAME)) {
                for (int i = 0; i < FRAME; ++i) ref[i] = int16_t(std::clamp(v.played.front(), -1.0f, 1.0f) * 32767), v.played.pop_front();
                echoed = true;
            }
        }
        double rawSum = 0, refSum = 0;
        for (int i = 0; i < FRAME; ++i) rawSum += double(raw[i]) * raw[i], refSum += echoed ? double(ref[i]) * ref[i] : 0.0;
        const float rawDb = float(10 * std::log10(rawSum / FRAME / (32768.0 * 32768.0) + 1e-9));
        const float refDb = float(10 * std::log10(refSum / FRAME / (32768.0 * 32768.0) + 1e-9));
        if (echoed && p.echo) speex_echo_cancellation(v.echo, raw, ref, clean);
        else std::copy(raw, raw + FRAME, clean);
        // 2. the noise, the voice's presence
        speex_preprocess_run(v.pre, clean);
        spx_int32_t prob = 0;   // (0 .. 100)
        speex_preprocess_ctl(v.pre, SPEEX_PREPROCESS_GET_PROB, &prob);
        const bool voice = prob > probStart || (v.wasVoice && prob > probGo);
        v.wasVoice = voice;
        // 3. the equaliser (and, voice only, the voice's band alone)
        std::vector<float> f(FRAME);
        double sum = 0;
        for (int i = 0; i < FRAME; ++i) {
            float x = float(clean[i]) / 32768.0f;
            if (p.voiceOnly) x = v.highCut.run(v.lowCut.run(x));
            for (Impl::Biquad& q : v.eq) x = q.run(x);
            f[size_t(i)] = std::clamp(x, -1.0f, 1.0f);
            sum += double(x) * x;
        }
        const float db = float(10 * std::log10(sum / FRAME + 1e-9));
        // 4. the gate: open on a voice louder than gateDb, held a little after. Guarding the echo: while the speakers
        //    play, the microphone must hear clearly more than they reach it with (how loud that is, learnt while no
        //    one here talks), else it is the speakers it hears: nothing goes
        const double t = now();
        const bool farTalking = echoed && refDb > -55;
        bool nearVoice = voice && db > p.gateDb;
        if (p.echoGuard && farTalking) {
            const float heard = rawDb - refDb;   // (the speakers' sound, as the microphone has it, against what they played)
            // (louder: learnt quickly, unless a voice here is likely, then slowly; quieter: forgotten slowly. An echo of
            //  someone's voice is a voice too: it is learnt all the same)
            const float up = nearVoice && heard > v.coupling + 3 ? 0.02f : 0.15f;
            v.coupling += (heard - v.coupling) * (heard > v.coupling ? up : 0.01f);
            v.coupling = std::clamp(v.coupling, -60.0f, 20.0f);
            if (rawDb < refDb + v.coupling + 9) nearVoice = false, v.heldUntil = t + 0.15;   // (only the speakers: held)
        }
        const bool held = p.echoGuard && t < v.heldUntil;
        if (held) nearVoice = false;
        if (nearVoice) v.gateUntil = t + 0.35;
        const bool open = t < v.gateUntil && !held;
        // the meters and the spectrum (log-spaced bands, Goertzel)
        float bands[BANDS];
        for (int b = 0; b < BANDS; ++b) {
            const float hz = 60 * std::pow(200.0f, (b + 0.5f) / BANDS), c = 2 * std::cos(2 * float(M_PI) * hz / RATE);
            float s1 = 0, s2 = 0;
            for (int i = 0; i < FRAME; ++i) {
                const float s0 = f[size_t(i)] + c * s1 - s2;
                s2 = s1, s1 = s0;
            }
            const float pw = (s1 * s1 + s2 * s2 - c * s1 * s2) / (FRAME * FRAME / 4.0f);
            bands[b] = 10 * std::log10(pw + 1e-9f);
        }
        {
            std::lock_guard<std::mutex> lock(v.capMutex);
            v.voiceDb = std::max(db, v.voiceDb - 1.5f);
            v.gate = open;
            v.echoHeld = held;
            for (int b = 0; b < BANDS; ++b) v.bands[size_t(b)] = std::max(bands[b], v.bands[size_t(b)] - 2.0f);
            for (int i = 0; i < FRAME; ++i) v.cleaned.push_back(open && transmitting_ ? f[size_t(i)] : 0.0f);
            std::lock_guard<std::mutex> tl(v.tapMutex);
            if (v.tapOn && v.tapSaid.size() < size_t(RATE) * 4)
                for (int i = 0; i < FRAME; ++i) v.tapSaid.push_back(open && transmitting_ ? f[size_t(i)] : 0.0f);
            while (v.cleaned.size() > 4096) v.cleaned.pop_front();
        }
        if (p.monitor) {   // (heard as the others hear it)
            std::lock_guard<std::mutex> lock(v.playMutex);
            Impl::Speaker& sp = v.speakers[0xFFFFFFFFu];
            sp.left = sp.right = open ? 1.0f : 0.0f;
            sp.pcm.insert(sp.pcm.end(), f.begin(), f.end());
            while (sp.pcm.size() > MAX_HELD) sp.pcm.pop_front();
            sp.heard = now();
        }
        // 5. coded and sent, while transmitting and the gate is open (with the frames just before it opened)
        if (!transmitting_ || !open) {
            v.preroll.push_back(std::move(f));
            while (v.preroll.size() > PREROLL / FRAME) v.preroll.pop_front();
            continue;
        }
        v.preroll.push_back(std::move(f));
        for (const std::vector<float>& fr : v.preroll) {
            unsigned char buf[1276];
            const int n = opus_encode_float(v.enc, fr.data(), FRAME, buf, sizeof buf);
            if (n > 0) v.packets.emplace_back(buf, buf + n);
        }
        v.preroll.clear();
    }
    v.pending.erase(v.pending.begin(), v.pending.begin() + long(at));
}

void Voice::recordSound(bool on) {
    std::lock_guard<std::mutex> lock(impl_->tapMutex);
    impl_->tapOn = on;
    impl_->tapHeard.clear(), impl_->tapSaid.clear();
}

void Voice::takeSound(std::vector<float>& heard, std::vector<float>& said) {
    std::lock_guard<std::mutex> lock(impl_->tapMutex);
    heard.swap(impl_->tapHeard), said.swap(impl_->tapSaid);
    impl_->tapHeard.clear(), impl_->tapSaid.clear();
}

std::vector<std::vector<uint8_t>> Voice::takePackets() {
    std::vector<std::vector<uint8_t>> out;
    out.swap(impl_->packets);
    return out;
}

std::vector<float> Voice::recent(size_t n) const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    const std::deque<float>& r = impl_->cleaned;
    const size_t k = std::min(n, r.size());
    return std::vector<float>(r.end() - long(k), r.end());
}

float Voice::level() const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    return impl_->captureOn ? impl_->levelDb + 20 * std::log10(std::max(micGain, 0.001f)) : -90.0f;
}
float Voice::voiceLevel() const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    return impl_->captureOn ? impl_->voiceDb : -90.0f;
}
float Voice::outputLevel() const {
    std::lock_guard<std::mutex> lock(impl_->playMutex);
    return impl_->outDb;
}
bool Voice::echoHeld() const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    return impl_->echoHeld;
}
float Voice::echoCoupling() const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    return impl_->coupling;
}
bool Voice::gateOpen() const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    return impl_->captureOn && impl_->gate;
}
std::vector<float> Voice::spectrum() const {
    std::lock_guard<std::mutex> lock(impl_->capMutex);
    return std::vector<float>(impl_->bands.begin(), impl_->bands.end());
}

void Voice::receive(uint32_t speaker, const uint8_t* data, size_t n) {
    Impl& v = *impl_;
    std::lock_guard<std::mutex> lock(v.playMutex);
    Impl::Speaker& sp = v.speakers[speaker];
    if (!sp.dec) {
        int err = 0;
        sp.dec = opus_decoder_create(RATE, 1, &err);
        if (!sp.dec) return;
    }
    float pcm[FRAME * 3];   // (a packet is up to 60 ms)
    const int got = opus_decode_float(sp.dec, data, opus_int32(n), pcm, FRAME * 3, 0);
    if (got <= 0) return;
    sp.pcm.insert(sp.pcm.end(), pcm, pcm + got);
    while (sp.pcm.size() > MAX_HELD) sp.pcm.pop_front();   // (fallen behind: catch up)
    sp.heard = now();
}

void Voice::receivePcm(uint32_t speaker, const int16_t* samples, size_t n) {
    Impl& v = *impl_;
    std::lock_guard<std::mutex> lock(v.playMutex);
    Impl::Speaker& sp = v.speakers[speaker];
    float last = sp.pcm.empty() ? 0 : sp.pcm.back();
    for (size_t i = 0; i < n; ++i) {   // (doubled, the steps smoothed)
        const float s = float(samples[i]) / 32768.0f;
        sp.pcm.push_back((last + s) / 2), sp.pcm.push_back(s);
        last = s;
    }
    while (sp.pcm.size() > MAX_HELD) sp.pcm.pop_front();
    sp.heard = now();
}

void Voice::setGains(uint32_t speaker, float left, float right) {
    std::lock_guard<std::mutex> lock(impl_->playMutex);
    auto it = impl_->speakers.find(speaker);
    if (it != impl_->speakers.end()) it->second.left = left, it->second.right = right;
    impl_->outGain = outGain;
}

void Voice::forget(uint32_t speaker) {
    std::lock_guard<std::mutex> lock(impl_->playMutex);
    auto it = impl_->speakers.find(speaker);
    if (it == impl_->speakers.end()) return;
    if (it->second.dec) opus_decoder_destroy(it->second.dec);
    impl_->speakers.erase(it);
}

double Voice::sinceHeard(uint32_t speaker) const {
    std::lock_guard<std::mutex> lock(impl_->playMutex);
    auto it = impl_->speakers.find(speaker);
    return it == impl_->speakers.end() || it->second.heard == 0 ? 1e9 : now() - it->second.heard;
}

} // namespace spatia

#pragma once
// Voice chat: the microphone, coded small (Opus, 20 ms at a time) to send, and what other players say, mixed into
// the speakers by how near they are and on which side (the game sets each one's left and right volume).
//
// miniaudio talks to the system's sound (PipeWire, PulseAudio, ALSA; WASAPI on Windows), loaded when the game runs;
// its capture and playback each run on their own thread, so what passes between them and the game goes through
// locked buffers. Each speaker's sound is held back a little (a jitter buffer) so it plays smoothly.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace spatia {

class Voice {
public:
    Voice();
    ~Voice();
    bool init(std::string& error);   // the system's sound (false: none, and why)
    bool ready() const;

    // the devices there are, by name (the system's default first: "")
    std::vector<std::string> inputs();
    std::vector<std::string> outputs();
    // open (or close) the microphone and the speakers; a name not found: the system's default
    void setInput(bool open, const std::string& device);
    void setOutput(bool open, const std::string& device);
    std::string inputError, outputError;   // why a device didn't open ("" if it did)

    // what is sent: the microphone's sound, cleaned (echo cancelled against what the speakers play, noise suppressed,
    // equalised), and only while the gate is open (a voice there, louder than gateDb): 20 ms Opus packets
    struct Processing {
        bool echo = true;            // echo cancellation (the speakers heard by the microphone taken out)
        // for playing without headphones: what is left of the speakers after cancelling suppressed hard, and the gate
        // kept shut while what the microphone hears is only the speakers (it learns how loud they reach it), so that
        // nobody hears themselves back through this player's microphone
        bool echoGuard = true;
        bool voiceOnly = true;       // only a voice's band (100 Hz .. 7.5 kHz), and a stricter test that it is a voice
        bool denoise = true;         // noise suppression
        int noiseDb = -30;           //   how far down noise is taken (-10 a little .. -50 a lot)
        bool agc = false;            // automatic gain (quiet voices brought up)
        float gateDb = -45;          // the gate: quieter than this (after cleaning) is silence, not sent
        float eq[5] = {0, 0, 0, 0, 0};   // the equaliser: dB at 120 Hz, 400 Hz, 1.2 kHz, 3.5 kHz, 9 kHz (-12 .. +12)
        bool monitor = false;        // hear yourself (as the others will)
    };
    Processing processing;
    static constexpr float EQ_HZ[5] = {120, 400, 1200, 3500, 9000};
    float micGain = 1;
    void transmit(bool on);              // open the microphone to the others (or close it)
    bool transmitting() const { return transmitting_; }
    void process();                      // the microphone's new sound, cleaned (call every frame, in the menus too)
    // for a recording: what the speakers play (stereo, interleaved) and what is said (mono, as sent: silence while not
    // sent), each at 48 kHz, kept from recordSound(true) until taken (a few seconds at most)
    void recordSound(bool on);
    void takeSound(std::vector<float>& heard, std::vector<float>& said);
    std::vector<std::vector<uint8_t>> takePackets();   // coded and waiting to be sent (call often)
    float level() const;                 // the microphone's loudness now (raw), dB (about -90 .. 0)
    float voiceLevel() const;            // after cleaning, dB
    float outputLevel() const;           // what the speakers play, dB
    bool gateOpen() const;               // a voice is going out now (or would, if transmitting)
    bool echoHeld() const;               // the speakers are what the microphone hears now: held back (echoGuard)
    float echoCoupling() const;          // how loud the speakers reach the microphone, dB (what echoGuard learnt)
    static constexpr int BANDS = 32;
    std::vector<float> spectrum() const; // the cleaned voice's loudness by band (log-spaced 60 Hz .. 12 kHz), dB
    // the cleaned voice's last n samples (48 kHz), silence while the gate is shut or the microphone isn't sent: lipsync
    std::vector<float> recent(size_t n) const;

    // what is heard: a packet from a speaker (decoded and buffered), how loud each speaker is in each ear
    float outGain = 1;
    void receive(uint32_t speaker, const uint8_t* data, size_t n);
    void receivePcm(uint32_t speaker, const int16_t* samples, size_t n);   // (a computer's: 24 kHz, already sound)
    void setGains(uint32_t speaker, float left, float right);
    void forget(uint32_t speaker);       // (gone: their buffer and decoder)
    double sinceHeard(uint32_t speaker) const;  // seconds since we last had sound from them (huge: never)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool transmitting_ = false;
};

} // namespace spatia

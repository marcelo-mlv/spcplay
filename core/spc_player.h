// Platform-independent SPC player built on blargg's snes_spc emulator.
// Thread model: one audio thread calls render(); the UI thread calls the
// setters and snapshot(). All public methods lock an internal mutex.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "id666.h"

struct Snes_Spc;

struct VoiceState {
    int vol_l = 0, vol_r = 0; // signed DSP volume registers
    int pitch = 0;            // 14-bit pitch register (0x1000 = native rate)
    int srcn = 0;             // sample/instrument number
    int envx = 0;             // envelope 0..127
    int outx = 0;             // last output sample (signed 8-bit)
    bool echo = false;        // EON bit
    bool noise = false;       // NON bit
    bool keyon = false;       // key-on detected since last snapshot
    bool muted = false;
};

struct PlayerSnapshot {
    bool loaded = false;
    bool playing = false;
    bool ended = false;
    double position_ms = 0;
    int length_ms = 0; // 0 = endless/unknown
    int fade_ms = 0;
    SpcTags tags;
    std::string filename;
    VoiceState voices[8];
    float peak_l = 0, peak_r = 0; // output peak since last snapshot (0..1)
    int main_vol_l = 0, main_vol_r = 0, echo_vol_l = 0, echo_vol_r = 0;
    int echo_feedback = 0, echo_delay = 0;
};

enum class LengthMode {
    Tag,     // use ID666 length + fade; default length when missing
    Endless, // never stop
};

struct PlayerSettings {
    double speed = 1.0;      // tempo multiplier (0.25 .. 4)
    double transpose = 0.0;  // key shift in semitones (-12 .. +12), independent of speed
    double amp = 1.0;        // pre-gain (0 .. 4)
    double volume = 0.8;     // master volume (0 .. 1)
    double separation = 1.0; // stereo width (0 = mono, 1 = normal, 2 = wide)
    bool echo = true;        // DSP echo enabled
    bool surround = true;    // allow phase-inverted (surround) volumes
    LengthMode length_mode = LengthMode::Tag;
    int default_length_ms = 120000; // when tag has no length (PLAYLENG)
    int default_fade_ms = 10000;    // FADELENG
    bool silence_detect = true;     // stop after silence (WAITLENG)
    int silence_ms = 3000;
    int force_length_ms = 0;  // >0 overrides tag/default length (used by export)
    int force_fade_ms = -1;   // >=0 overrides tag/default fade (used by export)
};

// Per-voice output written by render(): for each output frame, 8 voices x
// {left, right, scope}. left/right are the voice as heard (panned, no echo);
// scope is a mono view of the voice scaled by its volume. Muting is ignored.
constexpr int kVoiceOutStride = 24;

// Live scope ring channels: 0 = master L, 1 = master R, 2..9 = voice 1..8.
constexpr int kScopeChannels = 10;
constexpr int kScopeRing = 1 << 15;

class SpcPlayer {
public:
    explicit SpcPlayer(int output_rate);
    ~SpcPlayer();

    bool load(std::vector<uint8_t> data, const std::string& name, std::string* error);
    void unload();

    void play();
    void pause();
    void stop(); // rewind to start, paused
    bool is_playing();

    // Seeks in song time (ms). Seeking backwards reloads and fast-forwards.
    void seek(double ms);

    void set_settings(const PlayerSettings& s);
    PlayerSettings settings();

    void set_mute_mask(int mask);
    int mute_mask();

    // Fills `frames` stereo int16 frames at the output rate. Outputs silence
    // when paused/unloaded.
    // voice_out (optional) receives frames * kVoiceOutStride floats in the
    // same scale as `out` (before the master volume knob).
    void render(int16_t* out, int frames, float* voice_out = nullptr);

    // Live oscilloscope data (pre-volume, includes amp and fade).
    uint64_t scope_written();
    // Copies the n frames ending at `end` (exclusive) of channel c; frames that
    // are not available (too old / not yet written) are zero.
    void read_scope(int c, uint64_t end, int n, float* dst);

    std::vector<uint8_t> file_data();
    std::string file_name();

    // consume=true resets the peak/key-on accumulators (call once per UI frame).
    PlayerSnapshot snapshot(bool consume = true);

    int output_rate() const { return out_rate_; }

private:
    void restart_locked();
    void apply_emu_settings_locked();
    void fill_source_locked();
    int effective_length_locked() const;
    int effective_fade_locked() const;

    std::mutex mu_;
    std::unique_ptr<Snes_Spc> spc_;
    std::vector<uint8_t> file_;
    std::string name_;
    SpcTags tags_;
    PlayerSettings set_;
    int out_rate_;
    int mute_ = 0;
    bool loaded_ = false;
    bool playing_ = false;
    bool ended_ = false;
    double pos_ms_ = 0;
    double silence_run_ms_ = 0;

    // resampler state: source frames at 32 kHz
    std::vector<int16_t> src_; // interleaved stereo
    size_t src_frames_ = 0;
    size_t src_read_ = 0; // integer frame index of interpolation base
    double frac_ = 0;
    static constexpr int kSrcCh = 2 + kVoiceOutStride; // master L/R + voice taps
    float hist_[4][kSrcCh] = {}; // last 4 source frames for cubic interpolation
    std::vector<int16_t> tap_ring_;  // DSP voice tap ring
    std::vector<float> src_voice_;   // voice taps for the current chunk
    unsigned tap_read_ = 0;
    float voice_gain_[2] = {1, 1};   // main volume applied to stems (per chunk)
    std::vector<float> scope_;       // kScopeChannels x kScopeRing
    uint64_t scope_pos_ = 0;

    // indicator accumulation
    int prev_envx_[8] = {};
    bool keyon_acc_[8] = {};
    float peak_l_ = 0, peak_r_ = 0;
};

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
    double pitch = 1.0;      // resampling ratio (0.5 .. 2), changes key and speed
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
};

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
    void render(int16_t* out, int frames);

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
    float hist_[4][2] = {}; // last 4 source frames for cubic interpolation

    // indicator accumulation
    int prev_envx_[8] = {};
    bool keyon_acc_[8] = {};
    float peak_l_ = 0, peak_r_ = 0;
};

// Oscilloscope helpers shared by the live view and the video exporter.
#pragma once

#include <algorithm>
#include <vector>

// Stabilizes a periodic waveform between frames, in the spirit of corrscope:
// candidate windows are centred on rising zero crossings and the one that best
// correlates with the previous frame's window wins.
class ScopeTrigger {
public:
    // `buf` holds `len` samples; the newest are at the end. Returns the start
    // index of a `window`-sample view, chosen from the last window+search samples.
    int find(const float* buf, int len, int window, bool enabled);
    void reset() { prev_.clear(); }

private:
    std::vector<float> prev_; // previous window, decimated
};

struct ScopeStyle {
    float window_ms = 40;    // visible time span
    float gain = 1.0f;       // vertical scale (1 = full-scale fits the cell)
    bool normalize = true;   // auto-gain each channel to its recent peak
    bool trigger = true;     // stabilize with ScopeTrigger
    bool stereo_master = false;
};

// Peak-following auto gain with slow release (for ScopeStyle::normalize).
class ScopeAutoGain {
public:
    float update(const float* v, int n, float frame_seconds);
private:
    float peak_ = 0;
};

// Colors (0xRRGGBB): index 0 = master, 1..8 = voices.
constexpr unsigned kScopeColors[9] = {
    0xE6E6F0, 0xFF6B6B, 0xFFA94D, 0xFFD43B, 0x69DB7C, 0x38D9A9, 0x4DABF7, 0x9775FA, 0xF783AC,
};
constexpr unsigned kScopeColorR = 0xF783AC; // stereo master, right channel
constexpr unsigned kScopeColorL = 0x4DD4F7; // stereo master, left channel

enum class ScopeLayout { Master, Channels, ChannelsAndMaster };

struct ScopeCell {
    int ch; // -1 = master, 0..7 = voice
    float x, y, w, h;
};

// Splits a rectangle into scope cells. Channels use a cols x (8/cols) grid;
// ChannelsAndMaster puts the master in a full-width strip at the bottom.
std::vector<ScopeCell> scope_layout(ScopeLayout layout, float x, float y, float w, float h, int cols = 4);

// Computes stabilized, scaled waveforms for the master and the 8 voices.
// Source channels follow the scope ring order: 0 = master L, 1 = master R,
// 2..9 = voices. Results: wave(0) = master (mono, or L when stereo),
// wave(1) = master R (stereo only), wave(2 + v) = voice v; values ~[-1, 1].
class ScopeBank {
public:
    // fetch(channel, dst, n) must fill the n newest samples of `channel`.
    template <class Fetch>
    void compute(const ScopeStyle& st, int rate, float frame_seconds, Fetch&& fetch) {
        window_ = std::max(16, (int)(st.window_ms * rate / 1000.0f));
        int need = window_ * 2;
        buf_.resize((size_t)need);
        tmp_.resize((size_t)need);
        for (int c = 0; c < 10; ++c) waves_[c].assign((size_t)window_, 0.0f);
        // master: trigger on the mono mix, show mono or L/R with the same start
        fetch(0, buf_.data(), need);
        fetch(1, tmp_.data(), need);
        for (int i = 0; i < need; ++i) buf_[i] = 0.5f * (buf_[i] + tmp_[i]);
        if (st.stereo_master) {
            std::vector<float> left(need);
            fetch(0, left.data(), need);
            int s = trig_[0].find(buf_.data(), need, window_, st.trigger);
            emit(0, left.data() + s, st, frame_seconds);
            emit(1, tmp_.data() + s, st, frame_seconds);
        } else {
            int s = trig_[0].find(buf_.data(), need, window_, st.trigger);
            emit(0, buf_.data() + s, st, frame_seconds);
        }
        for (int v = 0; v < 8; ++v) {
            fetch(2 + v, buf_.data(), need);
            int s = trig_[2 + v].find(buf_.data(), need, window_, st.trigger);
            emit(2 + v, buf_.data() + s, st, frame_seconds);
        }
    }
    const std::vector<float>& wave(int c) const { return waves_[c]; }
    int window() const { return window_; }
    void reset() {
        for (auto& t : trig_) t.reset();
    }

private:
    void emit(int c, const float* src, const ScopeStyle& st, float frame_seconds);

    ScopeTrigger trig_[10];
    ScopeAutoGain gain_[10];
    std::vector<float> waves_[10];
    std::vector<float> buf_, tmp_;
    int window_ = 0;
};

#include "spc_player.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Snes_Spc.h"

namespace {

// Standard SPC700 IPL boot ROM (64 bytes).
const uint8_t kIplRom[64] = {
    0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0xC6, 0x1D, 0xD0, 0xFC, 0x8F, 0xAA, 0xF4, 0x8F, 0xBB, 0xF5, 0x78,
    0xCC, 0xF4, 0xD0, 0xFB, 0x2F, 0x19, 0xEB, 0xF4, 0xD0, 0xFC, 0x7E, 0xF4, 0xD0, 0x0B, 0xE4, 0xF5,
    0xCB, 0xF4, 0xD7, 0x00, 0xFC, 0xD0, 0xF3, 0xAB, 0x01, 0x10, 0xEF, 0x7E, 0xF4, 0x10, 0xEB, 0xBA,
    0xF6, 0xDA, 0x00, 0xBA, 0xF4, 0xC4, 0xF4, 0xDD, 0x5D, 0xD0, 0xDB, 0x1F, 0x00, 0x00, 0xC0, 0xFF,
};

constexpr int kSrcRate = 32000;
constexpr int kChunk = 512; // source frames emulated per refill
constexpr unsigned kTapFrames = 4096; // DSP voice tap ring (power of two)

inline float cubic(float y0, float y1, float y2, float y3, float t) {
    // Catmull-Rom spline
    float a0 = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
    float a1 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    float a2 = -0.5f * y0 + 0.5f * y2;
    return ((a0 * t + a1) * t + a2) * t + y1;
}

inline int sext8(int v) { return (int8_t)(uint8_t)v; }

} // namespace

SpcPlayer::SpcPlayer(int output_rate) : spc_(new Snes_Spc), out_rate_(output_rate) {
    spc_->init();
    spc_->init_rom(kIplRom);
    src_.resize(kChunk * 2);
    src_voice_.resize(kChunk * kVoiceOutStride);
    tap_ring_.resize(kTapFrames * kVoiceOutStride);
    scope_.assign((size_t)kScopeChannels * kScopeRing, 0.0f);
    Spc_Dsp& dsp = spc_->dsp_ref();
    dsp.voice_tap = tap_ring_.data();
    dsp.voice_tap_mask = kTapFrames - 1;
}

SpcPlayer::~SpcPlayer() = default;

bool SpcPlayer::load(std::vector<uint8_t> data, const std::string& name, std::string* error) {
    std::lock_guard<std::mutex> lk(mu_);
    if (const char* err = spc_->load_spc(data.data(), (long)data.size())) {
        if (error) *error = err;
        return false;
    }
    file_ = std::move(data);
    name_ = name;
    tags_ = parse_spc_tags(file_.data(), file_.size());
    loaded_ = true;
    restart_locked();
    playing_ = true;
    return true;
}

void SpcPlayer::unload() {
    std::lock_guard<std::mutex> lk(mu_);
    loaded_ = false;
    playing_ = false;
    file_.clear();
    name_.clear();
    tags_ = SpcTags{};
}

void SpcPlayer::restart_locked() {
    if (!loaded_) return;
    spc_->load_spc(file_.data(), (long)file_.size());
    spc_->clear_echo();
    apply_emu_settings_locked();
    pos_ms_ = 0;
    ended_ = false;
    silence_run_ms_ = 0;
    src_frames_ = src_read_ = 0;
    frac_ = 0;
    memset(hist_, 0, sizeof hist_);
    // Snes_Spc starts each song with a few frames of silence (half its extra
    // buffer); delay the voice taps by the same amount so they line up.
    std::fill(tap_ring_.begin(), tap_ring_.end(), (int16_t)0);
    spc_->dsp_ref().voice_tap_pos = 0;
    tap_read_ = 0u - (unsigned)(Snes_Spc::extra_size / 4);
    memset(prev_envx_, 0, sizeof prev_envx_);
    memset(keyon_acc_, 0, sizeof keyon_acc_);
}

void SpcPlayer::apply_emu_settings_locked() {
    spc_->mute_voices(mute_);
    spc_->disable_echo(!set_.echo);
    spc_->disable_surround(!set_.surround);
    int tempo = (int)std::lround(set_.speed * Snes_Spc::tempo_unit);
    spc_->set_tempo(std::clamp(tempo, (int)Snes_Spc::tempo_unit / 4, (int)Snes_Spc::tempo_unit * 4));
    spc_->dsp_ref().pitch_scale = (int)std::lround(65536.0 * std::exp2(set_.transpose / 12.0));
}

void SpcPlayer::play() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!loaded_) return;
    if (ended_) restart_locked();
    playing_ = true;
}

void SpcPlayer::pause() {
    std::lock_guard<std::mutex> lk(mu_);
    playing_ = false;
}

void SpcPlayer::stop() {
    std::lock_guard<std::mutex> lk(mu_);
    playing_ = false;
    restart_locked();
}

bool SpcPlayer::is_playing() {
    std::lock_guard<std::mutex> lk(mu_);
    return playing_;
}

void SpcPlayer::seek(double ms) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!loaded_) return;
    ms = std::max(0.0, ms);
    if (ms < pos_ms_) restart_locked();
    // Skip in emulated samples; song-time advances `speed` ms per ms of emu time.
    double delta_ms = ms - pos_ms_;
    long frames = (long)(delta_ms * kSrcRate / 1000.0 / set_.speed);
    const long step = 32000; // skip in 1 s pieces
    while (frames > 0) {
        long n = std::min(frames, step);
        spc_->skip((int)(n * 2));
        frames -= n;
    }
    pos_ms_ = ms;
    ended_ = false;
    silence_run_ms_ = 0;
    src_frames_ = src_read_ = 0;
    tap_read_ = spc_->dsp_ref().voice_tap_pos; // resync voice taps
}

void SpcPlayer::set_settings(const PlayerSettings& s) {
    std::lock_guard<std::mutex> lk(mu_);
    set_ = s;
    set_.speed = std::clamp(set_.speed, 0.25, 4.0);
    set_.transpose = std::clamp(set_.transpose, -24.0, 24.0);
    apply_emu_settings_locked();
}

PlayerSettings SpcPlayer::settings() {
    std::lock_guard<std::mutex> lk(mu_);
    return set_;
}

void SpcPlayer::set_mute_mask(int mask) {
    std::lock_guard<std::mutex> lk(mu_);
    mute_ = mask & 0xFF;
    spc_->mute_voices(mute_);
}

int SpcPlayer::mute_mask() {
    std::lock_guard<std::mutex> lk(mu_);
    return mute_;
}

int SpcPlayer::effective_length_locked() const {
    if (set_.force_length_ms > 0) return set_.force_length_ms;
    if (set_.length_mode == LengthMode::Endless) return 0;
    return tags_.length_ms > 0 ? tags_.length_ms : set_.default_length_ms;
}

int SpcPlayer::effective_fade_locked() const {
    if (set_.force_fade_ms >= 0) return set_.force_fade_ms;
    if (set_.force_length_ms > 0) return 0;
    if (set_.length_mode == LengthMode::Endless) return 0;
    if (tags_.length_ms > 0) return tags_.fade_ms;
    return set_.default_fade_ms;
}

void SpcPlayer::fill_source_locked() {
    spc_->play(kChunk * 2, src_.data());
    src_frames_ = kChunk;
    src_read_ = 0;

    // voice taps for exactly these kChunk frames (the DSP may be a few frames ahead)
    const short* tap = tap_ring_.data();
    for (int f = 0; f < kChunk; ++f, ++tap_read_) {
        const short* t = tap + (tap_read_ & (kTapFrames - 1)) * kVoiceOutStride;
        float* d = &src_voice_[(size_t)f * kVoiceOutStride];
        for (int k = 0; k < kVoiceOutStride; ++k) d[k] = t[k];
    }
    // main volume scales voices into the master mix (forced to 127 when echo is off)
    if (set_.echo) {
        voice_gain_[0] = sext8(spc_->dsp_reg(0x0C)) / 128.0f;
        voice_gain_[1] = sext8(spc_->dsp_reg(0x1C)) / 128.0f;
    } else {
        voice_gain_[0] = voice_gain_[1] = 127 / 128.0f;
    }

    // indicators: sample DSP registers once per chunk (~16 ms)
    for (int v = 0; v < 8; ++v) {
        int envx = spc_->dsp_reg(v * 0x10 + 8);
        if (envx > prev_envx_[v] + 8 || (prev_envx_[v] == 0 && envx > 0)) keyon_acc_[v] = true;
        prev_envx_[v] = envx;
    }
}

void SpcPlayer::render(int16_t* out, int frames, float* voice_out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!loaded_ || !playing_) {
        memset(out, 0, sizeof(int16_t) * 2 * frames);
        return;
    }

    const double step = (double)kSrcRate / out_rate_; // source frames per output frame
    const double ms_per_src = 1000.0 / kSrcRate * set_.speed;
    const int length = effective_length_locked();
    const int fade = effective_fade_locked();
    const float amp = (float)set_.amp;
    const float vol = (float)set_.volume;
    const float sep = (float)set_.separation;

    for (int i = 0; i < frames; ++i) {
        if (ended_) {
            out[2 * i] = out[2 * i + 1] = 0;
            if (voice_out) memset(voice_out + (size_t)i * kVoiceOutStride, 0, sizeof(float) * kVoiceOutStride);
            continue;
        }
        frac_ += step;
        while (frac_ >= 1.0) {
            frac_ -= 1.0;
            if (src_read_ >= src_frames_) fill_source_locked();
            memmove(hist_[0], hist_[1], sizeof(float) * kSrcCh * 3);
            hist_[3][0] = src_[2 * src_read_];
            hist_[3][1] = src_[2 * src_read_ + 1];
            const float* vs = &src_voice_[src_read_ * kVoiceOutStride];
            for (int k = 0; k < kVoiceOutStride; k += 3) {
                hist_[3][2 + k] = vs[k] * voice_gain_[0];
                hist_[3][3 + k] = vs[k + 1] * voice_gain_[1];
                hist_[3][4 + k] = vs[k + 2];
            }
            ++src_read_;
            pos_ms_ += ms_per_src;
        }
        float t = (float)frac_;
        float l = cubic(hist_[0][0], hist_[1][0], hist_[2][0], hist_[3][0], t);
        float r = cubic(hist_[0][1], hist_[1][1], hist_[2][1], hist_[3][1], t);

        // stereo separation
        float mid = 0.5f * (l + r), side = 0.5f * (l - r) * sep;
        l = mid + side;
        r = mid - side;

        float g = amp;
        if (length > 0 && pos_ms_ > length) {
            if (fade > 0 && pos_ms_ < length + fade) {
                float k = 1.0f - (float)((pos_ms_ - length) / fade);
                g *= k * k;
            } else {
                ended_ = true;
                g = 0;
            }
        }
        // per-voice outputs and the live scope ring (pre master volume)
        float* ring = scope_.data();
        size_t rp = scope_pos_ & (kScopeRing - 1);
        ring[rp] = l * g;
        ring[kScopeRing + rp] = r * g;
        for (int v = 0; v < 8; ++v) {
            int b = 2 + v * 3;
            float sc = cubic(hist_[0][b + 2], hist_[1][b + 2], hist_[2][b + 2], hist_[3][b + 2], t) * g;
            ring[(size_t)(2 + v) * kScopeRing + rp] = sc;
            if (voice_out) {
                float* d = voice_out + (size_t)i * kVoiceOutStride + v * 3;
                d[0] = cubic(hist_[0][b], hist_[1][b], hist_[2][b], hist_[3][b], t) * g;
                d[1] = cubic(hist_[0][b + 1], hist_[1][b + 1], hist_[2][b + 1], hist_[3][b + 1], t) * g;
                d[2] = sc;
            }
        }
        ++scope_pos_;

        g *= vol;
        l *= g;
        r *= g;
        float al = std::fabs(l) / 32768.0f, ar = std::fabs(r) / 32768.0f;
        peak_l_ = std::max(peak_l_, al);
        peak_r_ = std::max(peak_r_, ar);
        out[2 * i] = (int16_t)std::clamp(l, -32768.0f, 32767.0f);
        out[2 * i + 1] = (int16_t)std::clamp(r, -32767.0f, 32767.0f);

        // silence detection on the raw (pre-gain) signal
        if (set_.silence_detect && set_.length_mode != LengthMode::Endless) {
            if (std::fabs(hist_[2][0]) < 8 && std::fabs(hist_[2][1]) < 8)
                silence_run_ms_ += 1000.0 / out_rate_;
            else
                silence_run_ms_ = 0;
            if (silence_run_ms_ > set_.silence_ms && pos_ms_ > set_.silence_ms) ended_ = true;
        }
    }
}

PlayerSnapshot SpcPlayer::snapshot(bool consume) {
    std::lock_guard<std::mutex> lk(mu_);
    PlayerSnapshot s;
    s.loaded = loaded_;
    s.playing = playing_;
    s.ended = ended_;
    s.position_ms = pos_ms_;
    s.length_ms = loaded_ ? effective_length_locked() : 0;
    s.fade_ms = loaded_ ? effective_fade_locked() : 0;
    s.tags = tags_;
    s.filename = name_;
    s.peak_l = std::min(1.0f, peak_l_);
    s.peak_r = std::min(1.0f, peak_r_);
    if (consume) peak_l_ = peak_r_ = 0;
    if (!loaded_) return s;
    int eon = spc_->dsp_reg(0x4D), non = spc_->dsp_reg(0x3D);
    for (int v = 0; v < 8; ++v) {
        int b = v * 0x10;
        VoiceState& vs = s.voices[v];
        vs.vol_l = sext8(spc_->dsp_reg(b + 0));
        vs.vol_r = sext8(spc_->dsp_reg(b + 1));
        vs.pitch = (spc_->dsp_reg(b + 2) | spc_->dsp_reg(b + 3) << 8) & 0x3FFF;
        vs.srcn = spc_->dsp_reg(b + 4);
        vs.envx = spc_->dsp_reg(b + 8) & 0x7F;
        vs.outx = sext8(spc_->dsp_reg(b + 9));
        vs.echo = eon >> v & 1;
        vs.noise = non >> v & 1;
        vs.keyon = keyon_acc_[v];
        if (consume) keyon_acc_[v] = false;
        vs.muted = mute_ >> v & 1;
    }
    s.main_vol_l = sext8(spc_->dsp_reg(0x0C));
    s.main_vol_r = sext8(spc_->dsp_reg(0x1C));
    s.echo_vol_l = sext8(spc_->dsp_reg(0x2C));
    s.echo_vol_r = sext8(spc_->dsp_reg(0x3C));
    s.echo_feedback = sext8(spc_->dsp_reg(0x0D));
    s.echo_delay = (spc_->dsp_reg(0x7D) & 0x0F) * 16;
    return s;
}

uint64_t SpcPlayer::scope_written() {
    std::lock_guard<std::mutex> lk(mu_);
    return scope_pos_;
}

void SpcPlayer::read_scope(int c, uint64_t end, int n, float* dst) {
    std::lock_guard<std::mutex> lk(mu_);
    const float* ring = scope_.data() + (size_t)c * kScopeRing;
    for (int i = 0; i < n; ++i) {
        int64_t idx = (int64_t)end - n + i;
        bool ok = idx >= 0 && (uint64_t)idx < scope_pos_ && scope_pos_ - (uint64_t)idx <= (uint64_t)kScopeRing;
        dst[i] = ok ? ring[idx & (kScopeRing - 1)] : 0.0f;
    }
}

std::vector<uint8_t> SpcPlayer::file_data() {
    std::lock_guard<std::mutex> lk(mu_);
    return file_;
}

std::string SpcPlayer::file_name() {
    std::lock_guard<std::mutex> lk(mu_);
    return name_;
}

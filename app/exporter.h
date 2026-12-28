// Offline rendering of audio stems and oscilloscope videos. Shared by the
// native build (writes files / pipes to ffmpeg) and the web build (hands
// buffers to JavaScript encoders).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "scope.h"
#include "spc_player.h"

enum class ExportKind { Audio, Video };
enum class AudioTarget { Master, AllChannels, Channel };
enum class AudioFormat { Wav, Flac, Mp3, Opus };

struct ExportOptions {
    ExportKind kind = ExportKind::Video;

    // audio export
    AudioTarget target = AudioTarget::AllChannels;
    int channel = 0;            // for AudioTarget::Channel
    bool stems_stereo = true;   // per-channel files keep the voice's stereo panning
    AudioFormat format = AudioFormat::Wav;
    int sample_rate = 48000;    // 32000 = native S-DSP rate
    int mp3_kbps = 320;

    // video export
    ScopeLayout layout = ScopeLayout::ChannelsAndMaster;
    int width = 1920, height = 1080, fps = 60;
    ScopeStyle style;
    float line_width = 3.0f;    // in pixels at 1080p (scaled with height)
    bool glow = true;
    bool labels = true;
    bool title = true;

    // duration: 0 = song length (+fade) from the tags / player settings
    int length_ms = 0;
    int fade_ms = -1; // -1 = keep the song's fade
};

// Glyphs captured from the UI font atlas so the exporter can draw text
// without touching Dear ImGui from a worker thread.
struct GlyphFont {
    struct Glyph {
        float x0, y0, x1, y1; // quad relative to the pen position (pixels)
        float u0, v0, u1, v1; // atlas pixel rect
        float advance;
        bool valid = false;
    };
    int atlas_w = 0, atlas_h = 0;
    std::vector<uint8_t> alpha; // atlas coverage
    float size = 0;             // font pixel size
    Glyph glyphs[128];
};

struct ExportTrack {
    std::string name;  // e.g. "master", "ch1"
    int channels = 2;
    int source = -1;   // -1 master, 0..7 voice
};

class Exporter {
public:
    Exporter();
    ~Exporter();

    bool begin(std::vector<uint8_t> spc, const std::string& title, const PlayerSettings& settings, int mute,
               const ExportOptions& opt, std::shared_ptr<const GlyphFont> font, std::string* error);

    // Renders one video frame (video) or ~1/30 s (audio). Returns false when done.
    bool step();

    const std::vector<ExportTrack>& tracks() const { return tracks_; }
    // Interleaved int16 audio produced by the last step() for track i.
    const std::vector<int16_t>& step_audio(int i) const { return step_audio_[i]; }
    // RGBA frame produced by the last step() (video only).
    const uint8_t* frame() const { return (const uint8_t*)canvas_.data(); }
    int width() const { return opt_.width; }
    int height() const { return opt_.height; }
    const ExportOptions& options() const { return opt_; }

    double progress() const;             // 0..1
    int64_t total_frames() const { return total_out_ / spf_den_; } // video frames
    double duration_seconds() const { return (double)total_out_ / opt_.sample_rate; }
    int sample_rate() const { return opt_.sample_rate; }

private:
    void render_audio(int frames); // appends to fifo
    void draw_frame();

    // canvas helpers
    void fill_rect(int x0, int y0, int x1, int y1, uint32_t rgba);
    void stroke_rect(int x0, int y0, int x1, int y1, uint32_t rgba);
    void draw_wave(const std::vector<float>& w, float x, float y, float cw, float ch, uint32_t rgb, float width,
                   float alpha, float glow);
    void draw_text(float x, float y, const std::string& s, uint32_t rgb, float px, float alpha);
    void blend(int x, int y, uint32_t rgb, float a);

    ExportOptions opt_;
    std::unique_ptr<SpcPlayer> player_;
    std::shared_ptr<const GlyphFont> font_;
    std::string title_;
    std::vector<ExportTrack> tracks_;
    std::vector<std::vector<int16_t>> step_audio_;

    int64_t total_out_ = 0;   // total output frames to produce
    int64_t emitted_ = 0;     // output frames handed out
    int64_t generated_ = 0;   // output frames rendered by the player
    int64_t frame_index_ = 0; // video frame counter
    int spf_den_ = 1;         // samples per video frame (rounded)

    // fifo of rendered-but-not-emitted audio (video mode renders ahead for the scope)
    std::vector<int16_t> fifo_master_;
    std::vector<float> fifo_voice_;

    // scope history: 10 channels (master L, R, voices) at the output rate
    std::vector<float> hist_[10];
    ScopeBank bank_;
    int mute_ = 0;
    int srcn_[8] = {};

    std::vector<uint32_t> canvas_;
};

// Everything a platform needs to run an export of the current song.
struct ExportJob {
    std::vector<uint8_t> spc;
    std::string title;     // drawn in the video
    std::string base_name; // file name without extension
    PlayerSettings settings;
    int mute = 0;
    ExportOptions options;
    std::shared_ptr<const GlyphFont> font;
};

struct ExportStatus {
    bool running = false;
    float progress = 0;
    std::string message; // last result / error
};

// WAV (RIFF, 16-bit PCM) header for `frames` frames.
std::vector<uint8_t> wav_header(int rate, int channels, uint32_t frames);

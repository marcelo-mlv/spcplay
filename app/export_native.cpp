#include "export_native.h"

#include <unistd.h>

#include <cstdio>
#include <future>
#include <vector>
#include <cstdlib>

namespace {

std::string shell_quote(const std::string& s) {
    std::string r = "'";
    for (char c : s) {
        if (c == '\'') r += "'\\''";
        else r += c;
    }
    return r + "'";
}

const char* ext_for(AudioFormat f) {
    switch (f) {
    case AudioFormat::Flac: return ".flac";
    case AudioFormat::Mp3: return ".mp3";
    case AudioFormat::Opus: return ".opus";
    default: return ".wav";
    }
}

// Output sink for one audio track: a WAV file or an ffmpeg pipe.
struct Sink {
    FILE* f = nullptr;
    bool pipe = false;
    uint32_t frames = 0;
    int channels = 2;
    std::string path;
};

bool open_sink(Sink& k, const std::string& path, AudioFormat fmt, int rate, int channels, int kbps) {
    k.path = path;
    k.channels = channels;
    if (fmt == AudioFormat::Wav) {
        k.f = fopen(path.c_str(), "wb");
        if (!k.f) return false;
        auto h = wav_header(rate, channels, 0);
        fwrite(h.data(), 1, h.size(), k.f);
        return true;
    }
    std::string codec = fmt == AudioFormat::Flac  ? "-c:a flac"
                        : fmt == AudioFormat::Mp3 ? "-c:a libmp3lame -b:a " + std::to_string(kbps) + "k"
                                                  : "-c:a libopus -b:a 192k";
    std::string cmd = "ffmpeg -hide_banner -loglevel error -y -f s16le -ar " + std::to_string(rate) + " -ac " +
                      std::to_string(channels) + " -i - " + codec + " " + shell_quote(path);
    k.f = popen(cmd.c_str(), "w");
    k.pipe = true;
    return k.f != nullptr;
}

bool close_sink(Sink& k, int rate) {
    if (!k.f) return false;
    if (k.pipe) return pclose(k.f) == 0;
    auto h = wav_header(rate, k.channels, k.frames);
    fseek(k.f, 0, SEEK_SET);
    fwrite(h.data(), 1, h.size(), k.f);
    return fclose(k.f) == 0;
}

} // namespace

bool export_native(ExportJob job, const std::string& out_path, const ExportProgress& report,
                   const std::atomic<bool>& cancel, std::string* result) {
    Exporter ex;
    std::string err;
    const ExportOptions& o = job.options;
    if (!ex.begin(std::move(job.spc), job.title, job.settings, job.mute, o, job.font, &err)) {
        *result = "Export failed: " + err;
        return false;
    }
    const int rate = ex.sample_rate();
    std::vector<Sink> sinks(ex.tracks().size());
    bool ok = true;
    std::string tmp_video, tmp_audio;
    FILE* video = nullptr;

    if (o.kind == ExportKind::Video) {
        tmp_video = out_path + ".video.tmp.mp4";
        tmp_audio = out_path + ".audio.tmp.wav";
        std::string cmd = "ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt rgba -s " +
                          std::to_string(ex.width()) + "x" + std::to_string(ex.height()) + " -r " +
                          std::to_string(o.fps) + " -i - -an -c:v libx264 -preset veryfast -crf 18 -pix_fmt yuv420p " +
                          shell_quote(tmp_video);
        video = popen(cmd.c_str(), "w");
        ok = video && open_sink(sinks[0], tmp_audio, AudioFormat::Wav, rate, 2, 0);
    } else {
        for (size_t t = 0; t < sinks.size() && ok; ++t) {
            std::string path = out_path;
            if (sinks.size() > 1) path = out_path + " - " + ex.tracks()[t].name + ext_for(o.format);
            ok = open_sink(sinks[t], path, o.format, rate, ex.tracks()[t].channels, o.mp3_kbps);
        }
    }
    if (!ok) {
        *result = "Cannot write output (is ffmpeg installed?)";
        if (video) pclose(video);
        for (auto& k : sinks) close_sink(k, rate);
        return false;
    }

    size_t frame_bytes = (size_t)ex.width() * ex.height() * 4;
    std::vector<uint8_t> pending;
    std::future<bool> writer;
    int64_t n = 0;
    while (ok && !cancel && ex.step()) {
        for (size_t t = 0; t < sinks.size(); ++t) {
            const auto& a = ex.step_audio((int)t);
            if (fwrite(a.data(), 2, a.size(), sinks[t].f) != a.size()) ok = false;
            sinks[t].frames += (uint32_t)(a.size() / sinks[t].channels);
        }
        if (video) {
            // hand the frame to a writer thread so drawing the next frame
            // overlaps with ffmpeg consuming this one
            if (writer.valid() && !writer.get()) ok = false;
            pending.assign(ex.frame(), ex.frame() + frame_bytes);
            writer = std::async(std::launch::async, [&pending, video, frame_bytes] {
                return fwrite(pending.data(), 1, frame_bytes, video) == frame_bytes;
            });
        }
        if ((++n & 7) == 0) {
            char msg[96];
            if (video) snprintf(msg, sizeof msg, "Rendering frame %lld / %lld", (long long)n, (long long)ex.total_frames());
            else snprintf(msg, sizeof msg, "Rendering %.0f s of audio", ex.duration_seconds());
            report((float)ex.progress() * (video ? 0.95f : 1.0f), msg);
        }
    }
    if (writer.valid() && !writer.get()) ok = false;
    bool cancelled = cancel;
    for (auto& k : sinks) ok = close_sink(k, rate) && ok;
    if (video) ok = pclose(video) == 0 && ok;

    if (video && ok && !cancelled) {
        report(0.97f, "Muxing audio and video...");
        std::string cmd = "ffmpeg -hide_banner -loglevel error -y -i " + shell_quote(tmp_video) + " -i " +
                          shell_quote(tmp_audio) + " -c:v copy -c:a aac -b:a 320k -shortest -movflags +faststart " +
                          shell_quote(out_path);
        ok = system(cmd.c_str()) == 0;
    }
    if (video) {
        unlink(tmp_video.c_str());
        unlink(tmp_audio.c_str());
    }
    if (cancelled) {
        if (o.kind == ExportKind::Audio)
            for (auto& k : sinks) unlink(k.path.c_str());
        *result = "Export cancelled.";
        return false;
    }
    if (!ok) {
        *result = "Export failed (see terminal for ffmpeg errors).";
        return false;
    }
    *result = "Saved " + (sinks.size() > 1 ? out_path + " - *" + ext_for(o.format) : out_path);
    return true;
}


const char* export_ext(AudioFormat f) { return ext_for(f); }

bool export_has_ffmpeg() {
    static int has = -1;
    if (has < 0) has = system("command -v ffmpeg >/dev/null 2>&1") == 0 ? 1 : 0;
    return has == 1;
}

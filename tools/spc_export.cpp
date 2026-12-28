// Command-line exporter: oscilloscope videos and audio stems without the GUI.
//
//   spcplay-export song.spc -o out.mp4 [--layout both|channels|master]
//                  [--size 1920x1080] [--fps 60] [--window 40] [--gain 1]
//                  [--no-normalize] [--no-trigger] [--stereo] [--line 3]
//                  [--no-glow] [--no-labels] [--no-title]
//   spcplay-export song.spc -o out --audio [--stems | --channel N]
//                  [--format wav|flac|mp3|opus] [--rate 48000] [--mono]
//   common: [--length SEC] [--fade SEC] [--speed X] [--transpose SEMITONES] [--no-echo] [--mute 1,2,...]
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

#include "export_native.h"
#include "imgui.h"

std::shared_ptr<GlyphFont> glyph_font_from_imgui(ImFont* font);

namespace {
#include "font_roboto.inc"

int usage() {
    fprintf(stderr,
            "usage: spcplay-export song.spc -o OUT [--audio [--stems|--channel N] [--format wav|flac|mp3|opus]\n"
            "       [--rate HZ] [--mono]] [--layout both|channels|master] [--size WxH] [--fps N] [--window MS]\n"
            "       [--gain X] [--no-normalize] [--no-trigger] [--stereo] [--line PX] [--no-glow] [--no-labels]\n"
            "       [--no-title] [--length SEC] [--fade SEC] [--speed X] [--transpose SEMITONES] [--no-echo] [--mute 1,2,..]\n");
    return 2;
}
} // namespace

int main(int argc, char** argv) {
    std::string in, out;
    ExportJob job;
    ExportOptions& o = job.options;
    o.kind = ExportKind::Video;
    o.target = AudioTarget::Master;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { usage(); exit(2); }
            return argv[++i];
        };
        if (a == "-o") out = next();
        else if (a == "--audio") o.kind = ExportKind::Audio;
        else if (a == "--stems") o.target = AudioTarget::AllChannels;
        else if (a == "--channel") { o.target = AudioTarget::Channel; o.channel = atoi(next().c_str()) - 1; }
        else if (a == "--format") {
            std::string f = next();
            o.format = f == "flac" ? AudioFormat::Flac : f == "mp3" ? AudioFormat::Mp3 : f == "opus" ? AudioFormat::Opus : AudioFormat::Wav;
        }
        else if (a == "--rate") o.sample_rate = atoi(next().c_str());
        else if (a == "--mono") o.stems_stereo = false;
        else if (a == "--layout") {
            std::string l = next();
            o.layout = l == "master" ? ScopeLayout::Master : l == "channels" ? ScopeLayout::Channels : ScopeLayout::ChannelsAndMaster;
        }
        else if (a == "--size") sscanf(next().c_str(), "%dx%d", &o.width, &o.height);
        else if (a == "--fps") o.fps = atoi(next().c_str());
        else if (a == "--window") o.style.window_ms = (float)atof(next().c_str());
        else if (a == "--gain") o.style.gain = (float)atof(next().c_str());
        else if (a == "--normalize") o.style.normalize = true;
        else if (a == "--no-normalize") o.style.normalize = false;
        else if (a == "--no-trigger") o.style.trigger = false;
        else if (a == "--stereo") o.style.stereo_master = true;
        else if (a == "--line") o.line_width = (float)atof(next().c_str());
        else if (a == "--no-glow") o.glow = false;
        else if (a == "--no-labels") o.labels = false;
        else if (a == "--no-title") o.title = false;
        else if (a == "--length") o.length_ms = (int)(atof(next().c_str()) * 1000);
        else if (a == "--fade") o.fade_ms = (int)(atof(next().c_str()) * 1000);
        else if (a == "--speed") job.settings.speed = atof(next().c_str());
        else if (a == "--transpose" || a == "--pitch") job.settings.transpose = atof(next().c_str());
        else if (a == "--no-echo") job.settings.echo = false;
        else if (a == "--mute") {
            std::string m = next();
            for (char c : m)
                if (c >= '1' && c <= '8') job.mute |= 1 << (c - '1');
        }
        else if (!a.empty() && a[0] == '-') return usage();
        else in = a;
    }
    if (in.empty() || out.empty()) return usage();

    std::ifstream f(in, std::ios::binary);
    if (!f) { fprintf(stderr, "cannot read %s\n", in.c_str()); return 1; }
    job.spc.assign(std::istreambuf_iterator<char>(f), {});
    SpcTags t = parse_spc_tags(job.spc.data(), job.spc.size());
    job.title = t.title.empty() ? in.substr(in.find_last_of('/') + 1) : (t.game.empty() ? t.title : t.title + "  -  " + t.game);

    if (o.kind == ExportKind::Video) {
        ImGui::CreateContext();
        ImFont* big = ImGui::GetIO().Fonts->AddFontFromMemoryCompressedTTF(roboto_medium_compressed_data,
                                                                           roboto_medium_compressed_size, 48.0f);
        ImGui::GetIO().Fonts->Build();
        job.font = glyph_font_from_imgui(big);
    }
    // AllChannels takes a prefix; single files get their extension if missing
    if (o.kind == ExportKind::Audio && o.target != AudioTarget::AllChannels) {
        std::string ext = export_ext(o.format);
        if (out.size() < ext.size() || out.substr(out.size() - ext.size()) != ext) out += ext;
    }
    std::atomic<bool> cancel{false};
    std::string msg;
    int last = -1;
    bool ok = export_native(std::move(job), out,
                            [&](float p, const std::string& m) {
                                int pct = (int)(p * 100);
                                if (pct != last) { fprintf(stderr, "\r%3d%%  %s        ", pct, m.c_str()); last = pct; }
                            },
                            cancel, &msg);
    fprintf(stderr, "\n%s\n", msg.c_str());
    return ok ? 0 : 1;
}

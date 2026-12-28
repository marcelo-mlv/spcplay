#include "exporter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif

namespace {

inline uint32_t pack(uint32_t rgb, uint32_t a = 255) {
    // memory order R, G, B, A (little-endian uint32)
    return (a << 24) | ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
}

constexpr uint32_t kBg = 0x0A0A10;
constexpr uint32_t kBorder = 0x2A2840;
constexpr uint32_t kCenter = 0x1C1B2C;

void put_le(std::vector<uint8_t>& v, uint32_t x, int n) {
    for (int i = 0; i < n; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}

} // namespace

std::vector<uint8_t> wav_header(int rate, int channels, uint32_t frames) {
    std::vector<uint8_t> h;
    uint32_t bytes = frames * channels * 2;
    h.insert(h.end(), {'R', 'I', 'F', 'F'});
    put_le(h, 36 + bytes, 4);
    h.insert(h.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put_le(h, 16, 4);
    put_le(h, 1, 2);
    put_le(h, channels, 2);
    put_le(h, rate, 4);
    put_le(h, rate * channels * 2, 4);
    put_le(h, channels * 2, 2);
    put_le(h, 16, 2);
    h.insert(h.end(), {'d', 'a', 't', 'a'});
    put_le(h, bytes, 4);
    return h;
}

Exporter::Exporter() = default;
Exporter::~Exporter() = default;

bool Exporter::begin(std::vector<uint8_t> spc, const std::string& title, const PlayerSettings& settings, int mute,
                     const ExportOptions& opt, std::shared_ptr<const GlyphFont> font, std::string* error) {
    opt_ = opt;
    font_ = std::move(font);
    title_ = title;
    mute_ = mute;
    if (opt_.kind == ExportKind::Video) {
        opt_.sample_rate = 48000;
        opt_.fps = std::clamp(opt_.fps, 10, 120);
        opt_.width = std::clamp(opt_.width & ~1, 160, 7680);
        opt_.height = std::clamp(opt_.height & ~1, 120, 4320);
    }
    player_.reset(new SpcPlayer(opt_.sample_rate));
    if (!player_->load(std::move(spc), title, error)) return false;

    PlayerSettings s = settings;
    s.volume = 1.0;
    s.silence_detect = false;
    if (opt_.length_ms > 0) {
        s.force_length_ms = opt_.length_ms;
        s.force_fade_ms = opt_.fade_ms >= 0 ? opt_.fade_ms : 0;
    } else if (s.length_mode == LengthMode::Endless) {
        s.force_length_ms = s.default_length_ms;
        s.force_fade_ms = s.default_fade_ms;
    }
    player_->set_settings(s);
    player_->set_mute_mask(mute);
    PlayerSnapshot snap = player_->snapshot(false);
    double song_ms = snap.length_ms + std::max(0, snap.fade_ms);
    if (song_ms <= 0) song_ms = 120000;
    total_out_ = (int64_t)std::ceil(song_ms / 1000.0 * opt_.sample_rate / (s.speed * s.pitch));

    tracks_.clear();
    if (opt_.kind == ExportKind::Video || opt_.target == AudioTarget::Master) {
        tracks_.push_back({"master", 2, -1});
    } else if (opt_.target == AudioTarget::Channel) {
        int c = std::clamp(opt_.channel, 0, 7);
        tracks_.push_back({"ch" + std::to_string(c + 1), opt_.stems_stereo ? 2 : 1, c});
    } else {
        tracks_.push_back({"master", 2, -1});
        for (int v = 0; v < 8; ++v) tracks_.push_back({"ch" + std::to_string(v + 1), opt_.stems_stereo ? 2 : 1, v});
    }
    step_audio_.assign(tracks_.size(), {});
    emitted_ = generated_ = frame_index_ = 0;
    fifo_master_.clear();
    fifo_voice_.clear();
    for (auto& h : hist_) h.clear();
    bank_.reset();
    spf_den_ = opt_.kind == ExportKind::Video ? opt_.sample_rate / opt_.fps : std::max(1, opt_.sample_rate / 30);
    if (opt_.kind == ExportKind::Video) canvas_.assign((size_t)opt_.width * opt_.height, pack(kBg));
    return true;
}

double Exporter::progress() const {
    return total_out_ > 0 ? std::min(1.0, (double)emitted_ / total_out_) : 1.0;
}

void Exporter::render_audio(int frames) {
    std::vector<int16_t> out((size_t)frames * 2);
    std::vector<float> voice((size_t)frames * kVoiceOutStride);
    player_->render(out.data(), frames, voice.data());
    generated_ += frames;
    fifo_master_.insert(fifo_master_.end(), out.begin(), out.end());
    if (opt_.kind == ExportKind::Audio) {
        fifo_voice_.insert(fifo_voice_.end(), voice.begin(), voice.end());
        return;
    }
    // scope history (video)
    for (int i = 0; i < frames; ++i) {
        hist_[0].push_back(out[2 * i]);
        hist_[1].push_back(out[2 * i + 1]);
        for (int v = 0; v < 8; ++v) hist_[2 + v].push_back(voice[(size_t)i * kVoiceOutStride + v * 3 + 2]);
    }
    size_t keep = (size_t)opt_.sample_rate; // 1 s is plenty for any window
    if (hist_[0].size() > keep * 3)
        for (auto& h : hist_) h.erase(h.begin(), h.end() - keep);
}

bool Exporter::step() {
    for (auto& a : step_audio_) a.clear();
    if (emitted_ >= total_out_) return false;
    int n = (int)std::min<int64_t>(spf_den_, total_out_ - emitted_);

    if (opt_.kind == ExportKind::Video) {
        // render ahead by half a scope window so each frame is centred on its time
        int window = std::max(16, (int)(opt_.style.window_ms * opt_.sample_rate / 1000.0f));
        int64_t want = emitted_ + spf_den_ + window / 2;
        if (want > generated_) render_audio((int)(want - generated_));
        PlayerSnapshot snap = player_->snapshot(true);
        for (int v = 0; v < 8; ++v) srcn_[v] = snap.voices[v].srcn;
        draw_frame();
        ++frame_index_;
    } else {
        if (emitted_ + n > generated_) render_audio((int)(emitted_ + n - generated_));
    }

    // hand out n frames
    for (size_t t = 0; t < tracks_.size(); ++t) {
        const ExportTrack& tr = tracks_[t];
        auto& dst = step_audio_[t];
        dst.reserve((size_t)n * tr.channels);
        if (tr.source < 0) {
            dst.insert(dst.end(), fifo_master_.begin(), fifo_master_.begin() + (size_t)n * 2);
            continue;
        }
        for (int i = 0; i < n; ++i) {
            const float* v = &fifo_voice_[(size_t)i * kVoiceOutStride + tr.source * 3];
            auto cl = [](float x) { return (int16_t)std::clamp(x, -32768.0f, 32767.0f); };
            if (tr.channels == 2) {
                dst.push_back(cl(v[0]));
                dst.push_back(cl(v[1]));
            } else {
                dst.push_back(cl(0.5f * (v[0] + v[1])));
            }
        }
    }
    fifo_master_.erase(fifo_master_.begin(), fifo_master_.begin() + (size_t)n * 2);
    if (!fifo_voice_.empty())
        fifo_voice_.erase(fifo_voice_.begin(), fifo_voice_.begin() + (size_t)n * kVoiceOutStride);
    emitted_ += n;
    return true;
}

// ------------------------------------------------------------------ drawing

void Exporter::blend(int x, int y, uint32_t rgb, float a) {
    if (x < 0 || y < 0 || x >= opt_.width || y >= opt_.height || a <= 0) return;
    if (a > 1) a = 1;
    uint32_t& p = canvas_[(size_t)y * opt_.width + x];
    int ia = (int)(a * 256);
    int r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
    int sr = (rgb >> 16) & 0xFF, sg = (rgb >> 8) & 0xFF, sb = rgb & 0xFF;
    r += ((sr - r) * ia) >> 8;
    g += ((sg - g) * ia) >> 8;
    b += ((sb - b) * ia) >> 8;
    p = 0xFF000000u | (uint32_t)b << 16 | (uint32_t)g << 8 | (uint32_t)r;
}

void Exporter::fill_rect(int x0, int y0, int x1, int y1, uint32_t rgba) {
    x0 = std::max(0, x0); y0 = std::max(0, y0);
    x1 = std::min(opt_.width, x1); y1 = std::min(opt_.height, y1);
    for (int y = y0; y < y1; ++y) std::fill(&canvas_[(size_t)y * opt_.width + x0], &canvas_[(size_t)y * opt_.width + x1], rgba);
}

void Exporter::stroke_rect(int x0, int y0, int x1, int y1, uint32_t rgba) {
    fill_rect(x0, y0, x1, y0 + 1, rgba);
    fill_rect(x0, y1 - 1, x1, y1, rgba);
    fill_rect(x0, y0, x0 + 1, y1, rgba);
    fill_rect(x1 - 1, y0, x1, y1, rgba);
}

// Box blur of a w x h float image (radius r) along one axis.
static void box_blur(std::vector<float>& img, std::vector<float>& tmp, int w, int h, int r, bool horizontal) {
    tmp.resize(img.size());
    int len = horizontal ? w : h, lines = horizontal ? h : w;
    size_t step = horizontal ? 1 : (size_t)w, lstep = horizontal ? (size_t)w : 1;
    float inv = 1.0f / (2 * r + 1);
    for (int l = 0; l < lines; ++l) {
        const float* src = img.data() + l * lstep;
        float* dst = tmp.data() + l * lstep;
        float acc = 0;
        for (int i = 0; i <= r && i < len; ++i) acc += src[i * step];
        for (int i = 0; i < len; ++i) {
            dst[i * step] = acc * inv;
            int add = i + r + 1, sub = i - r;
            if (add < len) acc += src[add * step];
            if (sub >= 0) acc -= src[sub * step];
        }
    }
    img.swap(tmp);
}

// Anti-aliased thick polyline: segments stamp max coverage into a scratch
// buffer, which is then composited once (no double-blending at joints). The
// optional glow is a blurred, quarter-resolution copy of that coverage.
void Exporter::draw_wave(const std::vector<float>& w, float x, float y, float cw, float ch, uint32_t rgb,
                         float width, float alpha, float glow) {
    if (w.size() < 2 || alpha <= 0) return;
    thread_local std::vector<float> cover, low, tmp;
    int bx0 = (int)std::floor(x), by0 = (int)std::floor(y);
    int bw = (int)std::ceil(cw), bh = (int)std::ceil(ch);
    if (bw <= 0 || bh <= 0) return;
    cover.assign((size_t)bw * bh, 0.0f);
    int n = std::min((int)w.size(), std::max(2, (int)(cw * 1.5f)));
    float mid = ch * 0.5f, amp = ch * 0.45f, r = width * 0.5f;
    auto pt = [&](int i, float& px, float& py) {
        float t = (float)i / (n - 1);
        size_t k = (size_t)(t * (w.size() - 1));
        px = t * (cw - 1);
        py = mid - w[k] * amp;
    };
    int ymin = bh, ymax = -1;
    float ax, ay, bx, by;
    pt(0, ax, ay);
    for (int i = 1; i < n; ++i, ax = bx, ay = by) {
        pt(i, bx, by);
        int minx = std::max(0, (int)std::floor(std::min(ax, bx) - r - 1));
        int maxx = std::min(bw - 1, (int)std::ceil(std::max(ax, bx) + r + 1));
        int miny = std::max(0, (int)std::floor(std::min(ay, by) - r - 1));
        int maxy = std::min(bh - 1, (int)std::ceil(std::max(ay, by) + r + 1));
        ymin = std::min(ymin, miny);
        ymax = std::max(ymax, maxy);
        float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
        float inv = len2 > 0 ? 1.0f / len2 : 0.0f;
        const float ro = r + 0.5f, ro2 = ro * ro, ri2 = r > 0.5f ? (r - 0.5f) * (r - 0.5f) : 0.0f;
        for (int py = miny; py <= maxy; ++py) {
            float cy = py + 0.5f;
            // horizontal span of the capsule on this row
            int x_lo = minx, x_hi = maxx;
            if (std::fabs(dy) > 1e-4f) {
                float t0 = (cy - ro - ay) / dy, t1 = (cy + ro - ay) / dy;
                if (t0 > t1) std::swap(t0, t1);
                t0 = std::clamp(t0, 0.0f, 1.0f);
                t1 = std::clamp(t1, 0.0f, 1.0f);
                float xa = ax + t0 * dx, xb = ax + t1 * dx;
                x_lo = std::max(minx, (int)std::floor(std::min(xa, xb) - ro));
                x_hi = std::min(maxx, (int)std::ceil(std::max(xa, xb) + ro));
            }
            float* row = &cover[(size_t)py * bw];
            for (int px = x_lo; px <= x_hi; ++px) {
                if (row[px] >= 1.0f) continue;
                float cx = px + 0.5f;
                float t = std::clamp(((cx - ax) * dx + (cy - ay) * dy) * inv, 0.0f, 1.0f);
                float ex = ax + t * dx - cx, ey = ay + t * dy - cy;
                float d2 = ex * ex + ey * ey;
                if (d2 >= ro2) continue;
                float c = d2 <= ri2 ? 1.0f : ro - std::sqrt(d2);
                if (c > row[px]) row[px] = c > 1 ? 1 : c;
            }
        }
    }
    if (ymax < 0) return;

    if (glow > 0) {
        const int f = 4; // glow resolution divisor
        int gw = (bw + f - 1) / f, gh = (bh + f - 1) / f;
        low.assign((size_t)gw * gh, 0.0f);
        for (int py = ymin; py <= ymax; ++py)
            for (int px = 0; px < bw; ++px) low[(size_t)(py / f) * gw + px / f] += cover[(size_t)py * bw + px];
        for (auto& v : low) v *= 1.0f / (f * f);
        int gr = std::max(1, (int)(width * 2.5f / f));
        for (int pass = 0; pass < 2; ++pass) {
            box_blur(low, tmp, gw, gh, gr, true);
            box_blur(low, tmp, gw, gh, gr, false);
        }
        // composite block by block, skipping blocks whose neighbourhood is empty
        for (int by = 0; by < gh; ++by) {
            for (int bxk = 0; bxk < gw; ++bxk) {
                float mx = 0;
                for (int yy = std::max(0, by - 1); yy <= std::min(gh - 1, by + 1); ++yy)
                    for (int xx = std::max(0, bxk - 1); xx <= std::min(gw - 1, bxk + 1); ++xx)
                        mx = std::max(mx, low[(size_t)yy * gw + xx]);
                if (mx < 0.003f) continue;
                for (int py = by * f; py < std::min(bh, by * f + f); ++py) {
                    float gy = (py + 0.5f) / f - 0.5f;
                    int y0 = std::clamp((int)std::floor(gy), 0, gh - 1), y1 = std::min(gh - 1, y0 + 1);
                    float fy = std::clamp(gy - y0, 0.0f, 1.0f);
                    const float* r0 = &low[(size_t)y0 * gw];
                    const float* r1 = &low[(size_t)y1 * gw];
                    for (int px = bxk * f; px < std::min(bw, bxk * f + f); ++px) {
                        float gx = (px + 0.5f) / f - 0.5f;
                        int x0 = std::clamp((int)std::floor(gx), 0, gw - 1), x1 = std::min(gw - 1, x0 + 1);
                        float fx = std::clamp(gx - x0, 0.0f, 1.0f);
                        float g = (r0[x0] * (1 - fx) + r0[x1] * fx) * (1 - fy) + (r1[x0] * (1 - fx) + r1[x1] * fx) * fy;
                        blend(bx0 + px, by0 + py, rgb, std::min(1.0f, g * glow) * alpha);
                    }
                }
            }
        }
    }
    for (int py = ymin; py <= ymax; ++py) {
        const float* row = &cover[(size_t)py * bw];
        for (int px = 0; px < bw; ++px)
            if (row[px] > 0) blend(bx0 + px, by0 + py, rgb, row[px] * alpha);
    }
}

void Exporter::draw_text(float x, float y, const std::string& s, uint32_t rgb, float px, float alpha) {
    if (!font_ || font_->alpha.empty()) return;
    float sc = px / font_->size;
    float pen = x;
    for (unsigned char ch : s) {
        if (ch >= 128 || !font_->glyphs[ch].valid) ch = '?';
        const GlyphFont::Glyph& g = font_->glyphs[ch];
        if (!g.valid) continue;
        float qx0 = pen + g.x0 * sc, qy0 = y + g.y0 * sc, qx1 = pen + g.x1 * sc, qy1 = y + g.y1 * sc;
        for (int ty = (int)std::floor(qy0); ty < (int)std::ceil(qy1); ++ty) {
            for (int tx = (int)std::floor(qx0); tx < (int)std::ceil(qx1); ++tx) {
                float fu = g.u0 + (tx + 0.5f - qx0) / (qx1 - qx0) * (g.u1 - g.u0) - 0.5f;
                float fv = g.v0 + (ty + 0.5f - qy0) / (qy1 - qy0) * (g.v1 - g.v0) - 0.5f;
                int iu = (int)std::floor(fu), iv = (int)std::floor(fv);
                float au = fu - iu, av = fv - iv;
                auto at = [&](int u, int v) -> float {
                    if (u < 0 || v < 0 || u >= font_->atlas_w || v >= font_->atlas_h) return 0;
                    return font_->alpha[(size_t)v * font_->atlas_w + u] / 255.0f;
                };
                float a = (at(iu, iv) * (1 - au) + at(iu + 1, iv) * au) * (1 - av) +
                          (at(iu, iv + 1) * (1 - au) + at(iu + 1, iv + 1) * au) * av;
                blend(tx, ty, rgb, a * alpha);
            }
        }
        pen += g.advance * sc;
    }
}

void Exporter::draw_frame() {
    const int W = opt_.width, H = opt_.height;
    const float s = H / 1080.0f;
    std::fill(canvas_.begin(), canvas_.end(), pack(kBg));

    float top = 12 * s;
    if (opt_.title && !title_.empty()) {
        draw_text(28 * s, 16 * s, title_, 0xCFC8FF, 34 * s, 1.0f);
        top = 70 * s;
    }
    float m = 12 * s;
    // scope data: the newest samples end half a window after this frame's time
    int rate = opt_.sample_rate;
    bank_.compute(opt_.style, rate, 1.0f / opt_.fps, [&](int c, float* dst, int n) {
        const std::vector<float>& h = hist_[c];
        int have = (int)h.size();
        for (int i = 0; i < n; ++i) {
            int idx = have - n + i;
            dst[i] = idx >= 0 ? h[idx] : 0.0f;
        }
    });
    int cols = W >= H ? 4 : 2;
    auto cells = scope_layout(opt_.layout, m, top, W - 2 * m, H - top - m, cols);
    float lw = std::max(1.0f, opt_.line_width * s);
    auto draw_cell = [&](const ScopeCell& c) {
        float pad = 6 * s;
        int x0 = (int)(c.x + pad), y0 = (int)(c.y + pad), x1 = (int)(c.x + c.w - pad), y1 = (int)(c.y + c.h - pad);
        stroke_rect(x0, y0, x1, y1, pack(kBorder));
        fill_rect(x0 + 1, (y0 + y1) / 2, x1 - 1, (y0 + y1) / 2 + std::max(1, (int)s), pack(kCenter));
        float ix = x0 + 2, iy = y0 + 2, iw = (float)(x1 - x0 - 4), ih = (float)(y1 - y0 - 4);
        auto wave = [&](int idx, uint32_t rgb, float alpha) {
            draw_wave(bank_.wave(idx), ix, iy, iw, ih, rgb, lw, alpha, opt_.glow ? 1.6f : 0.0f);
        };
        float fpx = std::min(30 * s, ih * 0.22f);
        if (c.ch < 0) {
            if (opt_.style.stereo_master) {
                wave(0, kScopeColorL, 0.9f);
                wave(1, kScopeColorR, 0.9f);
            } else {
                wave(0, kScopeColors[0], 1.0f);
            }
            if (opt_.labels) draw_text(x0 + 12 * s, y0 + 8 * s, "Master", kScopeColors[0], fpx, 0.85f);
        } else {
            bool muted = mute_ >> c.ch & 1;
            uint32_t col = kScopeColors[1 + c.ch];
            wave(2 + c.ch, col, muted ? 0.0f : 1.0f);
            if (opt_.labels) {
                char buf[32];
                if (muted) snprintf(buf, sizeof buf, "%d  muted", c.ch + 1);
                else snprintf(buf, sizeof buf, "%d  #%d", c.ch + 1, srcn_[c.ch]);
                draw_text(x0 + 12 * s, y0 + 8 * s, buf, col, fpx, muted ? 0.4f : 0.9f);
            }
        }
    };

#ifdef __EMSCRIPTEN__
    for (const ScopeCell& c : cells) draw_cell(c);
#else
    // cells never overlap, so they can be drawn concurrently
    std::vector<std::thread> pool;
    for (const ScopeCell& c : cells) pool.emplace_back(draw_cell, c);
    for (auto& t : pool) t.join();
#endif
}

#include "scope.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr int kDecim = 256; // points used for correlation
}

int ScopeTrigger::find(const float* buf, int len, int window, bool enabled) {
    int latest = std::max(0, len - window);
    if (!enabled || window <= 4 || len < window + 4) {
        prev_.clear();
        return latest;
    }
    const int search = std::min(window, len - window); // candidate starts: [latest - search, latest]
    const int half = window / 2;
    const int lo = latest - search;

    // signal level, to ignore crossings in near-silence
    float peak = 0;
    for (int i = lo; i < len; ++i) peak = std::max(peak, std::fabs(buf[i]));
    if (peak < 1e-3f * 32768) {
        prev_.clear();
        return latest;
    }
    const float hyst = peak * 0.02f;

    const int step = std::max(1, window / kDecim);
    auto score = [&](int start) {
        if (prev_.empty()) return 0.0;
        double acc = 0;
        int k = 0;
        for (int i = 0; i < window && k < (int)prev_.size(); i += step, ++k) acc += buf[start + i] * prev_[k];
        return acc;
    };

    int best = -1;
    double best_score = -1e300;
    int tried = 0;
    // walk backwards from the newest candidate so that ties favour recent data
    for (int c = latest; c >= lo + 1 && tried < 64; --c) {
        int z = c + half;
        if (z <= 0 || z >= len) continue;
        if (buf[z - 1] <= 0 && buf[z] > 0) {
            // require a real rising edge (hysteresis) to skip noise wiggles
            float before = buf[std::max(0, z - 1 - step)], after = buf[std::min(len - 1, z + step)];
            if (after - before < hyst) continue;
            ++tried;
            double sc = prev_.empty() ? (double)-(latest - c) : score(c);
            if (sc > best_score) {
                best_score = sc;
                best = c;
            }
        }
    }
    int start = best >= 0 ? best : latest;

    prev_.clear();
    float norm = 0;
    for (int i = 0; i < window; i += step) norm = std::max(norm, std::fabs(buf[start + i]));
    norm = norm > 0 ? 1.0f / norm : 1.0f;
    for (int i = 0; i < window; i += step) prev_.push_back(buf[start + i] * norm);
    return start;
}

float ScopeAutoGain::update(const float* v, int n, float frame_seconds) {
    float p = 0;
    for (int i = 0; i < n; ++i) p = std::max(p, std::fabs(v[i]));
    if (p > peak_) peak_ = p;
    else peak_ = std::max(p, peak_ * std::pow(0.5f, frame_seconds / 0.6f)); // 0.6 s half-life
    const float floor = 0.02f * 32768;
    return 32768.0f / std::max(peak_, floor);
}

std::vector<ScopeCell> scope_layout(ScopeLayout layout, float x, float y, float w, float h, int cols) {
    std::vector<ScopeCell> cells;
    if (layout == ScopeLayout::Master) {
        cells.push_back({-1, x, y, w, h});
        return cells;
    }
    float gh = layout == ScopeLayout::ChannelsAndMaster ? h * 0.68f : h;
    cols = std::clamp(cols, 1, 8);
    int rows = (8 + cols - 1) / cols;
    float cw = w / cols, ch = gh / rows;
    for (int v = 0; v < 8; ++v)
        cells.push_back({v, x + (v % cols) * cw, y + (v / cols) * ch, cw, ch});
    if (layout == ScopeLayout::ChannelsAndMaster) cells.push_back({-1, x, y + gh, w, h - gh});
    return cells;
}

void ScopeBank::emit(int c, const float* src, const ScopeStyle& st, float frame_seconds) {
    float g = st.gain / 32768.0f;
    if (st.normalize) g = st.gain * 0.9f * gain_[c].update(src, window_, frame_seconds) / 32768.0f;
    std::vector<float>& w = waves_[c];
    for (int i = 0; i < window_; ++i) w[i] = std::clamp(src[i] * g, -1.25f, 1.25f);
}

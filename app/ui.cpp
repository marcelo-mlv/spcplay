// Player window (Dear ImGui) and application logic shared by both builds.
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <sstream>

#include "app.h"
#include "imgui.h"
#include "imgui_internal.h"

extern ImFont* g_font_title;
extern ImFont* g_font_h2;
extern ImFont* g_font_small;

App& app() {
    static App a;
    return a;
}

void save_config();

namespace {

bool g_config_dirty = false;
double g_last_save = 0;
float g_level[8][2] = {};
float g_kon_flash[8] = {};
float g_peak[2] = {};
bool g_seeking = false;
float g_seek_value = 0;
std::mt19937 g_rng{std::random_device{}()};
char g_filter[64] = "";

const char* kOrderNames[] = {"Sequential", "Repeat all", "Repeat one", "Shuffle", "Single (stop)"};

std::string fmt_time(double ms) {
    if (ms < 0) ms = 0;
    int s = (int)(ms / 1000);
    char b[32];
    snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
    return b;
}

void mark_dirty() { g_config_dirty = true; }

// Middle-click on the widget just drawn resets it to its default value,
// like in Ableton. Returns true when the value changed.
template <class T> bool middle_reset(T* v, T def) {
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle) && *v != def) {
        *v = def;
        return true;
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------- App logic

bool App::play_bytes(std::vector<uint8_t> bytes, const std::string& name) {
    std::string err;
    if (!player->load(std::move(bytes), name, &err)) {
        status = basename_of(name) + ": " + err;
        return false;
    }
    status.clear();
    was_playing_when_ended = false;
    return true;
}

void App::play_entry(int idx) {
    if (idx < 0 || idx >= playlist.size()) return;
    current = idx;
    selected = idx;
    PlaylistEntry& e = playlist.items[idx];
    if (e.data) {
        play_bytes(*e.data, e.location.empty() ? e.title : e.location);
        return;
    }
    std::string loc = e.location;
    status = "Loading " + e.title + "...";
    platform::read_bytes(loc, [idx, loc](bool ok, std::vector<uint8_t> d) {
        App& a = app();
        if (!ok) {
            a.status = "Cannot read " + loc;
            return;
        }
        if (idx < a.playlist.size() && a.playlist.items[idx].location == loc) {
            auto& entry = a.playlist.items[idx];
            entry.data = std::make_shared<std::vector<uint8_t>>(d);
            SpcTags t = parse_spc_tags(d.data(), d.size());
            entry.length_ms = t.length_ms;
        }
        if (a.current == idx) a.play_bytes(std::move(d), loc);
    });
}

void App::random_entry() {
    if (playlist.size() == 0) return;
    int n = playlist.size();
    int idx = (int)(g_rng() % n);
    if (n > 1 && idx == current) idx = (idx + 1) % n;
    play_entry(idx);
}

void App::next(int dir) {
    int n = playlist.size();
    if (n == 0) return;
    if (order == PlayOrder::Shuffle) {
        random_entry();
        return;
    }
    int idx = current < 0 ? (dir > 0 ? 0 : n - 1) : current + dir;
    if (idx < 0) idx = n - 1;
    if (idx >= n) idx = 0;
    play_entry(idx);
}

void App::add_file(const std::string& location, const std::string& display,
                   std::shared_ptr<std::vector<uint8_t>> data, bool play_now, bool append) {
    std::string lower = location;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    std::string base = location.substr(0, location.find_last_of("/\\") + 1);
    // Playlists
    if (lower.size() > 4 && (lower.rfind(".m3u") == lower.size() - 4 ||
                             lower.rfind(".stk") == lower.size() - 4 ||
                             lower.rfind(".lst") == lower.size() - 4)) {
        Playlist pl;
        if (lower.back() == 'u')
            pl = Playlist::from_m3u(std::string(data->begin(), data->end()), base);
        else
            pl = Playlist::from_stk(*data, base);
        int first = playlist.size();
        for (auto& e : pl.items) playlist.add(e);
        status = "Added " + std::to_string(pl.size()) + " entries";
        if (play_now && pl.size()) play_entry(first);
        mark_dirty();
        return;
    }
    // Already in the playlist: just select / play it.
    if (append && !location.empty()) {
        for (int i = 0; i < playlist.size(); ++i) {
            if (playlist.items[i].location != location) continue;
            playlist.items[i].data = data;
            if (play_now) {
                current = selected = i;
                play_bytes(*data, location);
            }
            return;
        }
    }
    PlaylistEntry e;
    e.location = location;
    e.title = display.empty() ? make_title(*data, location) : display;
    e.length_ms = parse_spc_tags(data->data(), data->size()).length_ms;
    e.data = data;
    if (append) {
        playlist.add(e);
        mark_dirty();
        if (play_now) {
            current = selected = playlist.size() - 1;
            play_bytes(*data, location.empty() ? e.title : location);
        }
    } else if (play_now) {
        current = -1;
        play_bytes(*data, location.empty() ? e.title : location);
    }
}

void App::apply_settings() {
    player->set_settings(settings);
    mark_dirty();
}

void App::update() {
    PlayerSnapshot s = player->snapshot(false);
    if (!s.ended) was_playing_when_ended = false;
    if (s.loaded && s.playing && s.ended && !was_playing_when_ended) {
        was_playing_when_ended = true;
        switch (order) {
        case PlayOrder::Single: player->stop(); break;
        case PlayOrder::RepeatOne: player->stop(); player->play(); break;
        case PlayOrder::Sequential:
            if (current >= 0 && current + 1 < playlist.size()) next(+1);
            else player->stop();
            break;
        case PlayOrder::RepeatAll: next(+1); break;
        case PlayOrder::Shuffle: random_entry(); break;
        }
    }
    double now = ImGui::GetTime();
    if (g_config_dirty && now - g_last_save > 0.2) {
        save_config();
        g_config_dirty = false;
        g_last_save = now;
    }
}

// ------------------------------------------------------------------ config

void save_config() {
    App& a = app();
    const PlayerSettings& s = a.settings;
    std::ostringstream o;
    o << "speed=" << s.speed << "\ntranspose=" << s.transpose << "\namp=" << s.amp << "\nvolume=" << s.volume
      << "\nseparation=" << s.separation << "\necho=" << s.echo << "\nsurround=" << s.surround
      << "\nendless=" << (s.length_mode == LengthMode::Endless) << "\ndeflen=" << s.default_length_ms
      << "\ndeffade=" << s.default_fade_ms << "\nsilence=" << s.silence_detect
      << "\norder=" << (int)a.order << "\nhex=" << a.hex << "\nmute=" << a.player->mute_mask()
      << "\nscope_layout=" << (int)a.scope_layout << "\nscope_window=" << a.scope.window_ms
      << "\nscope_gain=" << a.scope.gain << "\nscope_norm=" << a.scope.normalize
      << "\nscope_trig=" << a.scope.trigger << "\nscope_stereo=" << a.scope.stereo_master
      << "\npage=" << a.page << "\nstage=" << a.stage_view << "\n";
    platform::save_value("settings", o.str());
    platform::save_value("playlist", a.playlist.to_m3u());
}

void load_config() {
    App& a = app();
    std::istringstream in(platform::load_value("settings"));
    std::string line;
    PlayerSettings& s = a.settings;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        double v = atof(line.c_str() + eq + 1);
        if (k == "speed") s.speed = v;
        else if (k == "transpose") s.transpose = v;
        else if (k == "amp") s.amp = v;
        else if (k == "volume") s.volume = v;
        else if (k == "separation") s.separation = v;
        else if (k == "echo") s.echo = v != 0;
        else if (k == "surround") s.surround = v != 0;
        else if (k == "endless") s.length_mode = v != 0 ? LengthMode::Endless : LengthMode::Tag;
        else if (k == "deflen") s.default_length_ms = (int)v;
        else if (k == "deffade") s.default_fade_ms = (int)v;
        else if (k == "silence") s.silence_detect = v != 0;
        else if (k == "order") a.order = (PlayOrder)std::clamp((int)v, 0, 4);
        else if (k == "hex") a.hex = v != 0;
        else if (k == "mute") a.player->set_mute_mask((int)v);
        else if (k == "scope_layout") a.scope_layout = (ScopeLayout)std::clamp((int)v, 0, 2);
        else if (k == "scope_window") a.scope.window_ms = std::clamp((float)v, 5.0f, 200.0f);
        else if (k == "scope_gain") a.scope.gain = std::clamp((float)v, 0.25f, 8.0f);
        else if (k == "scope_norm") a.scope.normalize = v != 0;
        else if (k == "scope_trig") a.scope.trigger = v != 0;
        else if (k == "scope_stereo") a.scope.stereo_master = v != 0;
        else if (k == "page") a.page = std::clamp((int)v, -1, 4);
        else if (k == "stage") a.stage_view = std::clamp((int)v, 0, 1);
    }
    a.playlist = Playlist::from_m3u(platform::load_value("playlist"), "");
}

// --------------------------------------------------------------- shortcuts

void handle_shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    App& a = app();
    auto pressed = [](ImGuiKey k, bool repeat = false) { return ImGui::IsKeyPressed(k, repeat); };
    bool ctrl = io.KeyCtrl, shift = io.KeyShift, alt = io.KeyAlt;
    SpcPlayer& p = *a.player;
    auto toggle_play = [&] { p.is_playing() ? p.pause() : p.play(); };
    double pos = p.snapshot(false).position_ms;

    if (ctrl && pressed(ImGuiKey_O)) platform::open_files_dialog(true);
    if (ctrl && pressed(ImGuiKey_S)) platform::save_playlist_dialog();
    if (ctrl && pressed(ImGuiKey_P)) toggle_play();
    if (!ctrl && !shift && !alt && pressed(ImGuiKey_Space)) toggle_play();
    if (ctrl && pressed(ImGuiKey_R)) { p.stop(); p.play(); }
    if (ctrl && (pressed(ImGuiKey_T) || pressed(ImGuiKey_V))) p.stop();
    if (ctrl && pressed(ImGuiKey_X)) p.play();
    if (ctrl && pressed(ImGuiKey_C)) p.pause();
    if (ctrl && pressed(ImGuiKey_Z)) a.next(-1);
    if (ctrl && pressed(ImGuiKey_B)) a.next(+1);

    if (ctrl && pressed(ImGuiKey_LeftArrow, true)) { a.settings.speed = std::max(0.25, a.settings.speed - 0.05); a.apply_settings(); }
    if (ctrl && pressed(ImGuiKey_RightArrow, true)) { a.settings.speed = std::min(4.0, a.settings.speed + 0.05); a.apply_settings(); }
    if (!ctrl && !alt && pressed(ImGuiKey_LeftBracket, true)) { a.settings.transpose = std::max(-12.0, std::round(a.settings.transpose) - 1); a.apply_settings(); }
    if (!ctrl && !alt && pressed(ImGuiKey_RightBracket, true)) { a.settings.transpose = std::min(12.0, std::round(a.settings.transpose) + 1); a.apply_settings(); }
    if (shift && pressed(ImGuiKey_LeftArrow, true)) p.seek(pos - a.seek_step_ms);
    if (shift && pressed(ImGuiKey_RightArrow, true)) p.seek(pos + a.seek_step_ms);
    if (shift && pressed(ImGuiKey_UpArrow)) a.next(-1);
    if (shift && pressed(ImGuiKey_DownArrow)) a.next(+1);
    if (alt && pressed(ImGuiKey_UpArrow, true)) { a.settings.volume = std::min(1.0, a.settings.volume + 0.05); a.apply_settings(); }
    if (alt && pressed(ImGuiKey_DownArrow, true)) { a.settings.volume = std::max(0.0, a.settings.volume - 0.05); a.apply_settings(); }
    if (ctrl && pressed(ImGuiKey_UpArrow)) { a.playlist.move(a.selected, -1); if (a.selected > 0) a.selected--; mark_dirty(); }
    if (ctrl && pressed(ImGuiKey_DownArrow)) { a.playlist.move(a.selected, +1); if (a.selected + 1 < a.playlist.size()) a.selected++; mark_dirty(); }
    if (!ctrl && !shift && !alt) {
        if (pressed(ImGuiKey_UpArrow, true) && a.selected > 0) a.selected--;
        if (pressed(ImGuiKey_DownArrow, true) && a.selected + 1 < a.playlist.size()) a.selected++;
        if (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) a.play_entry(a.selected);
        if (pressed(ImGuiKey_Insert)) platform::open_files_dialog(true);
        if (pressed(ImGuiKey_Delete)) { a.playlist.remove(a.selected); mark_dirty(); }
        if (pressed(ImGuiKey_F12) || pressed(ImGuiKey_Pause)) { a.hex = !a.hex; mark_dirty(); }
        if (pressed(ImGuiKey_V)) a.scope_big = !a.scope_big;
        // keypad layout from the original player
        if (pressed(ImGuiKey_Keypad0)) p.stop();
        if (pressed(ImGuiKey_Keypad5)) toggle_play();
        if (pressed(ImGuiKey_Keypad8)) a.next(-1);
        if (pressed(ImGuiKey_Keypad2)) a.next(+1);
        if (pressed(ImGuiKey_Keypad4, true)) p.seek(pos - a.seek_step_ms);
        if (pressed(ImGuiKey_Keypad6, true)) p.seek(pos + a.seek_step_ms);
        if (pressed(ImGuiKey_KeypadSubtract, true)) { a.settings.volume = std::max(0.0, a.settings.volume - 0.05); a.apply_settings(); }
        if (pressed(ImGuiKey_KeypadAdd, true)) { a.settings.volume = std::min(1.0, a.settings.volume + 0.05); a.apply_settings(); }
    }
    if ((ctrl || shift) && (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter))) a.random_entry();
    if (ctrl && pressed(ImGuiKey_Delete)) { a.playlist.clear(); a.current = a.selected = -1; mark_dirty(); }

    int mute = p.mute_mask();
    for (int v = 0; v < 8; ++v) {
        if (pressed((ImGuiKey)(ImGuiKey_F1 + v))) {
            mute = ctrl ? (0xFF & ~(1 << v)) : (mute ^ (1 << v)); // Ctrl = solo
            p.set_mute_mask(mute);
            mark_dirty();
        }
    }
    if (pressed(ImGuiKey_F9)) { p.set_mute_mask(ctrl ? 0 : mute ^ 0xFF); mark_dirty(); }
}

// ---------------------------------------------------------------------- UI

namespace {

const ImU32 kAccent = IM_COL32(123, 107, 245, 255);
const ImU32 kAccentSoft = IM_COL32(123, 107, 245, 60);
const ImU32 kTextDim = IM_COL32(128, 128, 148, 255);
const ImU32 kTextBright = IM_COL32(232, 232, 240, 255);

ImU32 channel_color(int v, float alpha = 1.0f) {
    unsigned c = kScopeColors[1 + v];
    return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, (int)(255 * alpha));
}

// ---- small widgets

enum class Icon { Play, Pause, Stop, Prev, Next, Volume };

void draw_icon(ImDrawList* dl, Icon ic, ImVec2 c, float r, ImU32 col) {
    switch (ic) {
    case Icon::Play:
        dl->AddTriangleFilled(ImVec2(c.x - r * 0.42f, c.y - r * 0.62f), ImVec2(c.x - r * 0.42f, c.y + r * 0.62f),
                              ImVec2(c.x + r * 0.62f, c.y), col);
        break;
    case Icon::Pause:
        dl->AddRectFilled(ImVec2(c.x - r * 0.48f, c.y - r * 0.58f), ImVec2(c.x - r * 0.14f, c.y + r * 0.58f), col, 1.5f);
        dl->AddRectFilled(ImVec2(c.x + r * 0.14f, c.y - r * 0.58f), ImVec2(c.x + r * 0.48f, c.y + r * 0.58f), col, 1.5f);
        break;
    case Icon::Stop:
        dl->AddRectFilled(ImVec2(c.x - r * 0.45f, c.y - r * 0.45f), ImVec2(c.x + r * 0.45f, c.y + r * 0.45f), col, 2);
        break;
    case Icon::Prev:
        dl->AddRectFilled(ImVec2(c.x - r * 0.55f, c.y - r * 0.5f), ImVec2(c.x - r * 0.38f, c.y + r * 0.5f), col, 1);
        dl->AddTriangleFilled(ImVec2(c.x + r * 0.5f, c.y - r * 0.5f), ImVec2(c.x + r * 0.5f, c.y + r * 0.5f),
                              ImVec2(c.x - r * 0.32f, c.y), col);
        break;
    case Icon::Next:
        dl->AddRectFilled(ImVec2(c.x + r * 0.38f, c.y - r * 0.5f), ImVec2(c.x + r * 0.55f, c.y + r * 0.5f), col, 1);
        dl->AddTriangleFilled(ImVec2(c.x - r * 0.5f, c.y - r * 0.5f), ImVec2(c.x - r * 0.5f, c.y + r * 0.5f),
                              ImVec2(c.x + r * 0.32f, c.y), col);
        break;
    case Icon::Volume:
        dl->AddRectFilled(ImVec2(c.x - r * 0.7f, c.y - r * 0.22f), ImVec2(c.x - r * 0.35f, c.y + r * 0.22f), col, 1);
        dl->AddTriangleFilled(ImVec2(c.x - r * 0.45f, c.y), ImVec2(c.x + r * 0.05f, c.y - r * 0.6f),
                              ImVec2(c.x + r * 0.05f, c.y + r * 0.6f), col);
        dl->PathArcTo(c, r * 0.45f, -0.9f, 0.9f, 8);
        dl->PathStroke(col, 0, 1.5f);
        dl->PathArcTo(c, r * 0.75f, -0.9f, 0.9f, 10);
        dl->PathStroke(col, 0, 1.5f);
        break;
    }
}

// Round icon button; `primary` draws a filled accent circle (main play button).
bool icon_button(const char* id, Icon ic, float d, bool primary, const char* tip) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(id, ImVec2(d, d));
    bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c(p.x + d * 0.5f, p.y + d * 0.5f);
    if (primary) {
        dl->AddCircleFilled(c, d * 0.5f, act ? IM_COL32(150, 137, 255, 255) : hov ? IM_COL32(140, 126, 255, 255) : kAccent, 32);
        draw_icon(dl, ic, c, d * 0.32f, IM_COL32(14, 14, 20, 255));
    } else {
        if (hov) dl->AddCircleFilled(c, d * 0.5f, IM_COL32(255, 255, 255, act ? 34 : 18), 24);
        draw_icon(dl, ic, c, d * 0.30f, hov ? kTextBright : IM_COL32(190, 190, 205, 255));
    }
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

// Slim horizontal slider (seek / volume), drawn like a modern media player.
// Returns true while the value changes.
bool slim_slider(const char* id, float* v, float lo, float hi, float width, float height = 16) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, height));
    bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    bool changed = false;
    if (act && hi > lo) {
        float t = std::clamp((ImGui::GetIO().MousePos.x - p.x) / width, 0.0f, 1.0f);
        float nv = lo + t * (hi - lo);
        if (nv != *v) { *v = nv; changed = true; }
    }
    float t = hi > lo ? std::clamp((*v - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float cy = p.y + height * 0.5f, th = (hov || act) ? 3.0f : 2.0f;
    dl->AddRectFilled(ImVec2(p.x, cy - th), ImVec2(p.x + width, cy + th), IM_COL32(255, 255, 255, 30), th);
    dl->AddRectFilled(ImVec2(p.x, cy - th), ImVec2(p.x + width * t, cy + th), (hov || act) ? IM_COL32(150, 137, 255, 255) : kAccent, th);
    if (hov || act) dl->AddCircleFilled(ImVec2(p.x + width * t, cy), 6.5f, kTextBright, 20);
    return changed;
}

void small_caps(const char* text) {
    ImGui::PushFont(g_font_small);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.45f, 0.53f, 1));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// Segmented control (like a macOS / iOS toggle group).
bool segmented(const char* id, int* v, const char* const* items, int n) {
    bool changed = false;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, 0));
    for (int i = 0; i < n; ++i) {
        if (i) ImGui::SameLine();
        bool sel = *v == i;
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? ImVec4(0.48f, 0.42f, 0.96f, 1) : ImVec4(0.13f, 0.13f, 0.17f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sel ? ImVec4(0.55f, 0.50f, 1.0f, 1) : ImVec4(0.19f, 0.19f, 0.26f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? ImVec4(0.06f, 0.06f, 0.09f, 1) : ImVec4(0.75f, 0.75f, 0.82f, 1));
        if (ImGui::Button(items[i])) { *v = i; changed = true; }
        ImGui::PopStyleColor(3);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

// Text clipped with "..." to a maximum width, using the current font.
void text_ellipsis(const std::string& t, float max_w, ImU32 col) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetTextLineHeight();
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), p, ImVec2(p.x + max_w, p.y + h), p.x + max_w, p.x + max_w,
                              t.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(max_w, h));
}

// ---- player bar (now playing + transport + seek)

void draw_player_bar(const PlayerSnapshot& s) {
    App& a = app();
    SpcPlayer& p = *a.player;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 12));
    ImGui::BeginChild("player", ImVec2(0, 126), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar();
    const float full_w = ImGui::GetContentRegionAvail().x;
    const float right_w = 230; // transport block
    const float left_w = std::max(120.0f, full_w - right_w - 16);
    ImVec2 top = ImGui::GetCursorScreenPos();

    // -- now playing
    ImGui::BeginGroup();
    const SpcTags& t = s.tags;
    ImGui::PushFont(g_font_title);
    text_ellipsis(!s.loaded ? "No song loaded" : t.title.empty() ? basename_of(s.filename) : t.title, left_w,
                  s.loaded ? kTextBright : kTextDim);
    ImGui::PopFont();
    if (s.loaded) {
        std::string sub = t.game.empty() ? basename_of(s.filename) : t.game;
        if (!t.artist.empty()) sub += "   \xc2\xb7   " + t.artist;
        text_ellipsis(sub, left_w, IM_COL32(170, 162, 245, 255));
        std::string meta;
        auto add = [&](const char* k, const std::string& v) {
            if (v.empty()) return;
            if (!meta.empty()) meta += "    ";
            meta += std::string(k) + " " + v;
        };
        add("Dumped by", t.dumper);
        add("Date", t.date);
        add("", t.comment);
        ImGui::PushFont(g_font_small);
        text_ellipsis(meta.empty() ? basename_of(s.filename) : meta, left_w, kTextDim);
        ImGui::PopFont();
    } else {
        ImGui::PushFont(g_font_small);
        text_ellipsis(platform::is_web() ? "Pick a song in the Library, or open / drop an .spc file"
                                         : "Open an .spc file (Ctrl+O) or drop files onto the window",
                      left_w, kTextDim);
        ImGui::PopFont();
    }
    ImGui::EndGroup();

    // -- transport (right)
    ImGui::SetCursorScreenPos(ImVec2(top.x + full_w - right_w, top.y));
    ImGui::BeginGroup();
    const float bx = top.x + full_w - right_w;
    bool playing = s.playing && !s.ended;
    ImGui::SetCursorScreenPos(ImVec2(bx + 8, top.y + 6));
    if (icon_button("##prev", Icon::Prev, 34, false, "Previous (Shift+Up)")) a.next(-1);
    ImGui::SameLine(0, 10);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, top.y));
    if (icon_button("##play", playing ? Icon::Pause : Icon::Play, 46, true, "Play / pause (Space)"))
        playing ? p.pause() : p.play();
    ImGui::SameLine(0, 10);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, top.y + 6));
    if (icon_button("##next", Icon::Next, 34, false, "Next (Shift+Down)")) a.next(+1);
    ImGui::SameLine(0, 6);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, top.y + 6));
    if (icon_button("##stop", Icon::Stop, 34, false, "Stop (Ctrl+T)")) p.stop();
    ImGui::SetCursorScreenPos(ImVec2(bx + 8, top.y + 52));
    ImGui::SetNextItemWidth(right_w - 8);
    int order = (int)a.order;
    if (ImGui::Combo("##order", &order, kOrderNames, IM_ARRAYSIZE(kOrderNames))) {
        a.order = (PlayOrder)order;
        mark_dirty();
    }
    ImGui::SetItemTooltip("Play order");
    ImGui::EndGroup();

    // -- seek row
    ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + 84));
    double total = s.length_ms > 0 ? s.length_ms + s.fade_ms : std::max(s.position_ms + 1, 600000.0);
    float pos = g_seeking ? g_seek_value : (float)(s.position_ms / 1000.0);
    ImGui::PushFont(g_font_small);
    const float tw = 40, vol_w = 96;
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.65f, 0.72f, 1));
    ImGui::TextUnformatted(fmt_time(pos * 1000).c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine(tw + 4);
    float seek_w = full_w - (tw + 4) * 2 - vol_w - 60;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1);
    if (slim_slider("##seek", &pos, 0, (float)(total / 1000.0), seek_w, 18)) g_seek_value = pos;
    if (ImGui::IsItemActivated()) { g_seeking = true; g_seek_value = pos; }
    if (ImGui::IsItemDeactivated()) {
        g_seeking = false;
        if (s.loaded) p.seek(g_seek_value * 1000.0);
    }
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) {
        ImVec2 r0 = ImGui::GetItemRectMin();
        float tt = std::clamp((ImGui::GetIO().MousePos.x - r0.x) / seek_w, 0.0f, 1.0f);
        ImGui::SetTooltip("%s", fmt_time(tt * total).c_str());
    }
    // stereo output meter under the seek bar
    {
        ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
        for (int c = 0; c < 2; ++c) g_peak[c] = std::max(g_peak[c] * 0.90f, c ? s.peak_r : s.peak_l);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int c = 0; c < 2; ++c) {
            float y = r1.y + 3 + c * 3;
            dl->AddRectFilled(ImVec2(r0.x, y), ImVec2(r1.x, y + 2), IM_COL32(255, 255, 255, 12));
            float w = std::clamp(g_peak[c], 0.0f, 1.0f) * (r1.x - r0.x);
            dl->AddRectFilledMultiColor(ImVec2(r0.x, y), ImVec2(r0.x + w, y + 2), IM_COL32(80, 200, 140, 200),
                                        IM_COL32(80 + (int)(170 * g_peak[c]), 200, 140 - (int)(60 * g_peak[c]), 220),
                                        IM_COL32(80 + (int)(170 * g_peak[c]), 200, 140 - (int)(60 * g_peak[c]), 220),
                                        IM_COL32(80, 200, 140, 200));
        }
    }
    ImGui::SameLine(0, 8);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.65f, 0.65f, 0.72f, 1));
    ImGui::TextUnformatted(s.length_ms > 0 ? fmt_time(total).c_str() : "--:--");
    ImGui::PopStyleColor();
    // volume
    ImGui::SameLine(full_w - vol_w - 30);
    {
        ImVec2 ip = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(22, 18));
        draw_icon(ImGui::GetWindowDrawList(), Icon::Volume, ImVec2(ip.x + 11, ip.y + 10), 9, IM_COL32(170, 170, 185, 255));
    }
    ImGui::SameLine(0, 6);
    float vol = (float)a.settings.volume * 100;
    if (slim_slider("##vol", &vol, 0, 100, vol_w, 18) | middle_reset(&vol, (float)(PlayerSettings{}.volume * 100))) {
        a.settings.volume = vol / 100;
        a.apply_settings();
    }
    ImGui::SetItemTooltip("Volume %.0f%% (Alt+Up/Down, middle-click to reset)", vol);
    ImGui::PopFont();
    ImGui::EndChild();
}

// ---- mixer: one strip per DSP voice (replaces the old channel table)

void draw_mixer(const PlayerSnapshot& s, ImVec2 size) {
    App& a = app();
    SpcPlayer& p = *a.player;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float gap = 6, w = (size.x - gap * 7) / 8;
    const int mute = p.mute_mask();
    for (int v = 0; v < 8; ++v) {
        const VoiceState& vs = s.voices[v];
        const float x = p0.x + v * (w + gap), y = p0.y, x1 = x + w, y1 = p0.y + size.y;
        const bool muted = mute >> v & 1;
        const bool solo = mute == (0xFF & ~(1 << v));
        const ImU32 col = channel_color(v, muted ? 0.35f : 1.0f);
        g_kon_flash[v] = vs.keyon && s.playing ? 1.0f : g_kon_flash[v] * 0.85f;

        dl->AddRectFilled(ImVec2(x, y), ImVec2(x1, y1), IM_COL32(20, 20, 28, 255), 8);
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x1, y + 4), col, 8, ImDrawFlags_RoundCornersTop);
        char num[4];
        snprintf(num, sizeof num, "%d", v + 1);
        dl->AddText(g_font_h2, g_font_h2->FontSize, ImVec2(x + 10, y + 9), col, num);
        // key-on LED
        ImVec2 led(x1 - 14, y + 20);
        dl->AddCircleFilled(led, 4.5f, IM_COL32(40, 40, 52, 255), 12);
        if (g_kon_flash[v] > 0.05f) dl->AddCircleFilled(led, 4.5f, channel_color(v, g_kon_flash[v]), 12);

        // mute / solo
        ImGui::PushID(v);
        const float bw = (w - 20 - 4) / 2;
        ImGui::SetCursorScreenPos(ImVec2(x + 10, y + 36));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 2));
        ImGui::PushStyleColor(ImGuiCol_Button, muted ? ImVec4(0.85f, 0.30f, 0.30f, 1) : ImVec4(0.15f, 0.15f, 0.20f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, muted ? ImVec4(0.06f, 0.06f, 0.08f, 1) : ImVec4(0.75f, 0.75f, 0.82f, 1));
        if (ImGui::Button("M", ImVec2(bw, 0))) { p.set_mute_mask(mute ^ (1 << v)); mark_dirty(); }
        ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("Mute channel %d (F%d)", v + 1, v + 1);
        ImGui::SameLine(0, 4);
        ImGui::PushStyleColor(ImGuiCol_Button, solo ? ImVec4(0.98f, 0.80f, 0.25f, 1) : ImVec4(0.15f, 0.15f, 0.20f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, solo ? ImVec4(0.06f, 0.06f, 0.08f, 1) : ImVec4(0.75f, 0.75f, 0.82f, 1));
        if (ImGui::Button("S", ImVec2(bw, 0))) { p.set_mute_mask(solo ? 0 : (0xFF & ~(1 << v))); mark_dirty(); }
        ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("Solo channel %d (Ctrl+F%d)", v + 1, v + 1);
        ImGui::PopStyleVar();
        ImGui::PopID();

        // L/R level meters (envelope x voice volume)
        const float info_h = 4 * 15 + 24;
        const float my0 = y + 66, my1 = std::max(my0 + 12, y1 - info_h - 6);
        float env = vs.envx / 127.0f;
        float tl = s.playing && !muted ? env * std::abs(vs.vol_l) / 127.0f : 0;
        float tr = s.playing && !muted ? env * std::abs(vs.vol_r) / 127.0f : 0;
        g_level[v][0] = std::max(g_level[v][0] * 0.88f, tl);
        g_level[v][1] = std::max(g_level[v][1] * 0.88f, tr);
        const float mw = 9, mx = x + w * 0.5f - mw - 2;
        for (int c = 0; c < 2; ++c) {
            float bx = mx + c * (mw + 4);
            dl->AddRectFilled(ImVec2(bx, my0), ImVec2(bx + mw, my1), IM_COL32(32, 32, 44, 255), 3);
            float h = std::clamp(g_level[v][c], 0.0f, 1.0f) * (my1 - my0);
            if (h > 1) {
                ImU32 top = vs.noise ? IM_COL32(255, 190, 90, muted ? 90 : 255) : channel_color(v, muted ? 0.35f : 1.0f);
                ImU32 bot = vs.noise ? IM_COL32(255, 190, 90, 70) : channel_color(v, 0.30f);
                dl->AddRectFilledMultiColor(ImVec2(bx, my1 - h), ImVec2(bx + mw, my1), top, top, bot, bot);
            }
        }
        dl->AddText(g_font_small, g_font_small->FontSize, ImVec2(mx - 1, my1 + 2), kTextDim, "L");
        dl->AddText(g_font_small, g_font_small->FontSize, ImVec2(mx + mw + 5, my1 + 2), kTextDim, "R");

        // register details
        char val[24];
        float iy = y1 - info_h + 10;
        auto row = [&](const char* k, const char* vtxt) {
            dl->AddText(g_font_small, g_font_small->FontSize, ImVec2(x + 10, iy), kTextDim, k);
            float tw = g_font_small->CalcTextSizeA(g_font_small->FontSize, FLT_MAX, 0, vtxt).x;
            dl->AddText(g_font_small, g_font_small->FontSize, ImVec2(x1 - 10 - tw, iy), IM_COL32(210, 210, 222, 255), vtxt);
            iy += 15;
        };
        snprintf(val, sizeof val, a.hex ? "%02X" : "%d", vs.srcn);
        row("SRC", val);
        snprintf(val, sizeof val, a.hex ? "%04X" : "%d", vs.pitch);
        row("PITCH", val);
        if (vs.pitch > 0) snprintf(val, sizeof val, "%+.1f", 12.0 * std::log2(vs.pitch / 4096.0) + a.settings.transpose);
        else snprintf(val, sizeof val, "-");
        row("KEY", val);
        if (a.hex) snprintf(val, sizeof val, "%02X %02X", vs.vol_l & 0xFF, vs.vol_r & 0xFF);
        else snprintf(val, sizeof val, "%d %d", vs.vol_l, vs.vol_r);
        row("VOL", val);
        // echo / noise chips
        auto chip = [&](float cx, const char* label, bool on, ImU32 on_col) {
            float tw = g_font_small->CalcTextSizeA(g_font_small->FontSize, FLT_MAX, 0, label).x;
            ImVec2 c0(cx, iy + 2), c1(cx + tw + 10, iy + 18);
            dl->AddRectFilled(c0, c1, on ? on_col : IM_COL32(32, 32, 44, 255), 4);
            dl->AddText(g_font_small, g_font_small->FontSize, ImVec2(c0.x + 5, c0.y + 1),
                        on ? IM_COL32(14, 14, 20, 255) : IM_COL32(90, 90, 105, 255), label);
            return c1.x;
        };
        float cx = chip(x + 10, "ECHO", vs.echo, IM_COL32(110, 200, 255, 255));
        chip(cx + 4, "NOISE", vs.noise, IM_COL32(255, 180, 90, 255));
    }
    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(size);
}

void draw_settings() {
    App& a = app();
    PlayerSettings& st = a.settings;
    bool changed = false;
    float speed = (float)st.speed * 100, amp = (float)st.amp * 100,
          sep = (float)st.separation * 100;
    ImGui::SeparatorText("Sound");
    auto slider = [&](const char* label, float* v, float lo, float hi, const char* fmt, float def) {
        ImGui::PushID(label);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(130);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70);
        bool c = ImGui::SliderFloat("##s", v, lo, hi, fmt);
        c |= middle_reset(v, def);
        if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) ImGui::SetTooltip("Middle-click to reset");
        ImGui::SameLine();
        if (ImGui::Button("Reset", ImVec2(-1, 0))) { *v = def; c = true; }
        ImGui::PopID();
        changed |= c;
    };
    slider("Speed (tempo)", &speed, 25, 400, "%.0f%%", 100);
    {
        // Key in whole semitones (+ optional cents), applied inside the DSP like
        // the original player: the sample playback rate changes, timing does not.
        ImGui::PushID("transpose");
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Key (transpose)");
        ImGui::SameLine(130);
        int semis = (int)std::lround(st.transpose);
        int cents = (int)std::lround((st.transpose - semis) * 100);
        const float w = ImGui::GetContentRegionAvail().x - 70;
        ImGui::SetNextItemWidth(w * 0.62f);
        bool c = ImGui::SliderInt("##semi", &semis, -12, 12, semis == 0 ? "0 semitones" : "%+d semitones");
        c |= middle_reset(&semis, 0);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shifts the key without changing speed ([ / ] keys). Middle-click to reset.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70);
        c |= ImGui::SliderInt("##cents", &cents, -50, 50, cents == 0 ? "0 cents" : "%+d cents");
        c |= middle_reset(&cents, 0);
        ImGui::SameLine();
        if (ImGui::Button("Reset", ImVec2(-1, 0))) { semis = 0; cents = 0; c = true; }
        if (c) { st.transpose = semis + cents / 100.0; changed = true; }
        ImGui::PopID();
    }
    slider("Amplification", &amp, 0, 400, "%.0f%%", 100);
    slider("Stereo separation", &sep, 0, 200, "%.0f%%", 100);
    st.speed = speed / 100;
    st.amp = amp / 100;
    st.separation = sep / 100;
    changed |= ImGui::Checkbox("Echo", &st.echo);
    ImGui::SameLine(130);
    changed |= ImGui::Checkbox("Surround (phase inversion)", &st.surround);
    ImGui::SeparatorText("Playback");
    bool endless = st.length_mode == LengthMode::Endless;
    if (ImGui::Checkbox("Endless", &endless)) {
        st.length_mode = endless ? LengthMode::Endless : LengthMode::Tag;
        changed = true;
    }
    ImGui::SameLine(130);
    changed |= ImGui::Checkbox("Skip after 3 s of silence", &st.silence_detect);
    float deflen = st.default_length_ms / 1000.0f, deffade = st.default_fade_ms / 1000.0f;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Default length");
    ImGui::SameLine(130);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("##deflen", &deflen, 10, 600, "%.0f s") | middle_reset(&deflen, PlayerSettings{}.default_length_ms / 1000.0f)) { st.default_length_ms = (int)(deflen * 1000); changed = true; }
    ImGui::SameLine();
    ImGui::TextUnformatted("fade");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    if (ImGui::SliderFloat("##deffade", &deffade, 0, 30, "%.0f s") | middle_reset(&deffade, PlayerSettings{}.default_fade_ms / 1000.0f)) { st.default_fade_ms = (int)(deffade * 1000); changed = true; }
    ImGui::TextDisabled("(used when the SPC has no ID666 length)");
    ImGui::SeparatorText("Display");
    if (ImGui::Checkbox("Hex numbers (F12)", &a.hex)) mark_dirty();
    if (changed) a.apply_settings();
}

void draw_playlist() {
    App& a = app();
    if (ImGui::Button("Add...")) platform::open_files_dialog(true);
    ImGui::SameLine();
    if (ImGui::Button("Remove")) { a.playlist.remove(a.selected); mark_dirty(); }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { a.playlist.clear(); a.current = a.selected = -1; mark_dirty(); }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##up", ImGuiDir_Up) && a.selected > 0) { a.playlist.move(a.selected, -1); a.selected--; mark_dirty(); }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##down", ImGuiDir_Down) && a.selected + 1 < a.playlist.size()) { a.playlist.move(a.selected, +1); a.selected++; mark_dirty(); }
    ImGui::SameLine();
    if (ImGui::Button("Save .m3u")) platform::save_playlist_dialog();
    ImGui::SameLine();
    if (ImGui::Button("Load")) platform::load_playlist_dialog();
    ImGui::SameLine();
    ImGui::TextDisabled("%d tracks", a.playlist.size());

    ImGui::BeginChild("pl", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (int i = 0; i < a.playlist.size(); ++i) {
        auto& e = a.playlist.items[i];
        ImGui::PushID(i);
        char num[16];
        snprintf(num, sizeof num, "%s%3d.", i == a.current ? ">" : " ", i + 1);
        std::string text = std::string(num) + " " + e.title;
        if (i == a.current) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.70f, 1, 1));
        if (ImGui::Selectable(text.c_str(), i == a.selected, ImGuiSelectableFlags_AllowDoubleClick)) {
            a.selected = i;
            if (ImGui::IsMouseDoubleClicked(0)) a.play_entry(i);
        }
        if (i == a.current) ImGui::PopStyleColor();
        if (e.length_ms > 0) {
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 40 + ImGui::GetCursorStartPos().x);
            ImGui::TextDisabled("%s", fmt_time(e.length_ms).c_str());
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("PL_ITEM", &i, sizeof(int));
            ImGui::TextUnformatted(e.title.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("PL_ITEM")) {
                int from = *(const int*)pl->Data;
                PlaylistEntry moved = a.playlist.items[from];
                a.playlist.remove(from);
                a.playlist.add(moved, i);
                if (a.current == from) a.current = i;
                a.selected = i;
                mark_dirty();
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
    }
    if (a.playlist.size() == 0) ImGui::TextDisabled("Playlist is empty.");
    ImGui::EndChild();
}

void draw_library() {
    App& a = app();
    if (!a.library_loaded) {
        ImGui::TextDisabled("Loading library...");
        return;
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Filter songs...", g_filter, sizeof g_filter);
    std::string f = g_filter;
    std::transform(f.begin(), f.end(), f.begin(), ::tolower);
    ImGui::BeginChild("lib", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (size_t gi = 0; gi < a.library.size(); ++gi) {
        auto& g = a.library[gi];
        ImGui::PushID((int)gi);
        bool open = ImGui::TreeNodeEx(g.name.c_str(), f.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 110 + ImGui::GetCursorStartPos().x);
        if (ImGui::SmallButton("Add all to playlist")) {
            int first = a.playlist.size();
            for (auto& t : g.tracks) {
                PlaylistEntry e;
                e.location = t.file;
                e.title = t.title + " - " + g.name;
                e.length_ms = t.length_ms;
                a.playlist.add(e);
            }
            mark_dirty();
            if (!a.player->snapshot(false).playing) a.play_entry(first);
        }
        if (open) {
            for (size_t ti = 0; ti < g.tracks.size(); ++ti) {
                auto& t = g.tracks[ti];
                std::string lt = t.title;
                std::transform(lt.begin(), lt.end(), lt.begin(), ::tolower);
                std::string lg = g.name;
                std::transform(lg.begin(), lg.end(), lg.begin(), ::tolower);
                if (!f.empty() && lt.find(f) == std::string::npos && lg.find(f) == std::string::npos) continue;
                ImGui::PushID((int)ti);
                if (ImGui::Selectable(t.title.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
                    // Click plays the track (added to the playlist so next/prev work).
                    int found = -1;
                    for (int i = 0; i < a.playlist.size(); ++i)
                        if (a.playlist.items[i].location == t.file) found = i;
                    if (found < 0) {
                        PlaylistEntry e;
                        e.location = t.file;
                        e.title = t.title + " - " + g.name;
                        e.length_ms = t.length_ms;
                        a.playlist.add(e);
                        found = a.playlist.size() - 1;
                        mark_dirty();
                    }
                    a.play_entry(found);
                }
                if (t.length_ms > 0) {
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 40 + ImGui::GetCursorStartPos().x);
                    ImGui::TextDisabled("%s", fmt_time(t.length_ms).c_str());
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

} // namespace

// ------------------------------------------------------------- oscilloscope

uint64_t audio_play_cursor();
int audio_rate();

namespace {

ScopeBank g_scope;
std::vector<float> g_fetch_tmp;

ImU32 scope_color(int idx, float alpha = 1.0f) {
    unsigned c = kScopeColors[idx];
    return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, (int)(255 * alpha));
}

void draw_wave(ImDrawList* dl, const std::vector<float>& w, ImVec2 p0, ImVec2 size, ImU32 col, float thick) {
    if (w.empty()) return;
    int n = std::min((int)w.size(), std::max(2, (int)(size.x * 2)));
    static std::vector<ImVec2> pts;
    pts.resize(n);
    float mid = p0.y + size.y * 0.5f, amp = size.y * 0.45f;
    for (int i = 0; i < n; ++i) {
        float t = (float)i / (n - 1);
        int k = (int)(t * (w.size() - 1));
        pts[i] = ImVec2(p0.x + t * size.x, mid - w[k] * amp);
    }
    dl->AddPolyline(pts.data(), n, col, ImDrawFlags_None, thick);
}

void draw_scope_controls() {
    App& a = app();
    const char* layouts[] = {"Master", "Channels", "Channels + master"};
    int lay = (int)a.scope_layout;
    ImGui::SetNextItemWidth(150);
    if (ImGui::Combo("##layout", &lay, layouts, 3)) { a.scope_layout = (ScopeLayout)lay; mark_dirty(); }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(118);
    if (ImGui::SliderFloat("##win", &a.scope.window_ms, 5, 200, "Window %.0f ms") | middle_reset(&a.scope.window_ms, ScopeStyle{}.window_ms)) mark_dirty();
    ImGui::SetItemTooltip("Visible time span (middle-click to reset)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(104);
    if (ImGui::SliderFloat("##gain", &a.scope.gain, 0.25f, 8, "Gain %.2fx", ImGuiSliderFlags_Logarithmic) | middle_reset(&a.scope.gain, ScopeStyle{}.gain)) mark_dirty();
    ImGui::SetItemTooltip("Vertical zoom (middle-click to reset)");
    ImGui::SameLine();
    if (ImGui::Button("Options")) ImGui::OpenPopup("scope_opts");
    if (ImGui::BeginPopup("scope_opts")) {
        if (ImGui::Checkbox("Normalize", &a.scope.normalize)) mark_dirty();
        ImGui::SameLine(); ImGui::TextDisabled("auto-scale each channel to its recent peak");
        if (ImGui::Checkbox("Trigger", &a.scope.trigger)) mark_dirty();
        ImGui::SameLine(); ImGui::TextDisabled("stabilize waves (zero crossing + correlation)");
        if (ImGui::Checkbox("Stereo master", &a.scope.stereo_master)) mark_dirty();
        ImGui::SameLine(); ImGui::TextDisabled("left (blue) and right (pink) separately");
        ImGui::EndPopup();
    }
}

float scope_controls_width() {
    const ImGuiStyle& st = ImGui::GetStyle();
    return 150 + 118 + 104 + ImGui::CalcTextSize("Options").x + st.FramePadding.x * 2 + st.ItemSpacing.x * 3;
}

void draw_scope(const PlayerSnapshot& s, float height) {
    App& a = app();
    SpcPlayer& p = *a.player;
    ImGuiIO& io = ImGui::GetIO();

    // data
    int rate = audio_rate();
    // centre the window on what is playing now (the ring runs ahead of playback)
    uint64_t cursor = std::min(audio_play_cursor() + (uint64_t)(a.scope.window_ms * rate / 2000.0f), p.scope_written());
    g_scope.compute(a.scope, rate, io.DeltaTime, [&](int c, float* dst, int n) { p.read_scope(c, cursor, n, dst); });

    // canvas
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 size(ImGui::GetContentRegionAvail().x, height > 0 ? height : ImGui::GetContentRegionAvail().y);
    if (size.y < 60) size.y = 60;
    ImGui::InvisibleButton("##scope", size);
    bool clicked = ImGui::IsItemClicked();
    ImVec2 mouse = io.MousePos;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), IM_COL32(9, 9, 13, 255), 8);
    int cols = size.x < 520 ? 2 : 4;
    auto cells = scope_layout(a.scope_layout, p0.x, p0.y, size.x, size.y, cols);
    int mute = p.mute_mask();
    float thick = size.y > 400 ? 2.0f : 1.5f;
    for (const ScopeCell& c : cells) {
        ImVec2 cp(c.x + 2, c.y + 2), cs(c.w - 4, c.h - 4);
        dl->AddRect(cp, ImVec2(cp.x + cs.x, cp.y + cs.y), IM_COL32(255, 255, 255, 16), 6);
        dl->AddLine(ImVec2(cp.x, cp.y + cs.y * 0.5f), ImVec2(cp.x + cs.x, cp.y + cs.y * 0.5f), IM_COL32(32, 30, 48, 255));
        dl->PushClipRect(cp, ImVec2(cp.x + cs.x, cp.y + cs.y), true);
        char label[48];
        if (c.ch < 0) {
            if (a.scope.stereo_master) {
                draw_wave(dl, g_scope.wave(0), cp, cs, IM_COL32(0x4D, 0xD4, 0xF7, 220), thick);
                draw_wave(dl, g_scope.wave(1), cp, cs, IM_COL32(0xF7, 0x83, 0xAC, 220), thick);
            } else {
                draw_wave(dl, g_scope.wave(0), cp, cs, scope_color(0), thick);
            }
            snprintf(label, sizeof label, "Master");
            dl->AddText(ImVec2(cp.x + 6, cp.y + 3), scope_color(0, 0.8f), label);
        } else {
            bool muted = mute >> c.ch & 1;
            draw_wave(dl, g_scope.wave(2 + c.ch), cp, cs, scope_color(1 + c.ch, muted ? 0.25f : 1.0f), thick);
            const VoiceState& vs = s.voices[c.ch];
            if (muted) snprintf(label, sizeof label, "%d  muted", c.ch + 1);
            else snprintf(label, sizeof label, a.hex ? "%d  #%02X" : "%d  #%d", c.ch + 1, vs.srcn);
            dl->AddText(ImVec2(cp.x + 6, cp.y + 3), scope_color(1 + c.ch, muted ? 0.4f : 0.9f), label);
            if (clicked && mouse.x >= c.x && mouse.x < c.x + c.w && mouse.y >= c.y && mouse.y < c.y + c.h) {
                p.set_mute_mask(io.KeyCtrl ? (0xFF & ~(1 << c.ch)) : (mute ^ (1 << c.ch)));
                mark_dirty();
            }
        }
        dl->PopClipRect();
    }
    if (ImGui::IsItemHovered() && a.scope_layout != ScopeLayout::Master)
        ImGui::SetTooltip("Click a channel to mute it, Ctrl+click to solo");
}

} // namespace

// ------------------------------------------------------------------ export

extern ImFont* g_video_font;
std::shared_ptr<GlyphFont> glyph_font_from_imgui(ImFont* font);

namespace {

std::shared_ptr<const GlyphFont> capture_video_font() {
    static std::shared_ptr<const GlyphFont> cached;
    if (!cached && g_video_font) cached = glyph_font_from_imgui(g_video_font);
    return cached;
}

std::string safe_name(std::string s) {
    for (auto& c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s.empty() ? "spc" : s;
}

void start_export(const PlayerSnapshot& s, ExportKind kind) {
    App& a = app();
    ExportJob job;
    job.spc = a.player->file_data();
    if (job.spc.empty()) return;
    const SpcTags& t = s.tags;
    std::string song = t.title.empty() ? basename_of(s.filename) : t.title;
    if (song.size() > 4 && (song.substr(song.size() - 4) == ".spc" || song.substr(song.size() - 4) == ".SPC"))
        song = song.substr(0, song.size() - 4);
    job.title = t.game.empty() ? song : song + "  -  " + t.game;
    job.base_name = safe_name(t.game.empty() ? song : t.game + " - " + song);
    job.settings = a.settings;
    job.mute = a.player->mute_mask();
    job.options = a.export_opt;
    job.options.kind = kind;
    job.options.style = a.scope;
    job.options.layout = a.scope_layout;
    job.font = capture_video_font();
    platform::start_export(std::move(job));
}

void draw_export(const PlayerSnapshot& s) {
    App& a = app();
    ExportOptions& o = a.export_opt;
    ExportStatus st = platform::export_status();
    bool web = platform::is_web();

    if (st.running) {
        char buf[32];
        snprintf(buf, sizeof buf, "%.0f%%", st.progress * 100);
        ImGui::ProgressBar(st.progress, ImVec2(-90, 0), buf);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(-1, 0))) platform::cancel_export();
        ImGui::TextDisabled("%s", st.message.c_str());
        return;
    }
    if (!st.message.empty()) ImGui::TextColored(ImVec4(0.6f, 0.9f, 0.6f, 1), "%s", st.message.c_str());
    if (!s.loaded) {
        ImGui::TextDisabled("Load a song to export it.");
        return;
    }

    ImGui::BeginChild("export", ImVec2(0, 0));
    // ---- duration
    ImGui::SeparatorText("Length");
    bool custom = o.length_ms > 0;
    if (ImGui::Checkbox("Custom length", &custom)) {
        o.length_ms = custom ? std::max(10000, s.length_ms > 0 ? s.length_ms : 120000) : 0;
        if (custom && o.fade_ms < 0) o.fade_ms = 5000;
    }
    ImGui::SameLine();
    if (custom) {
        float len = o.length_ms / 1000.0f, fade = std::max(0, o.fade_ms) / 1000.0f;
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderFloat("##len", &len, 1, 900, "%.0f s") | middle_reset(&len, (s.length_ms > 0 ? s.length_ms : 120000) / 1000.0f)) o.length_ms = (int)(len * 1000);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        if (ImGui::SliderFloat("fade##f", &fade, 0, 30, "%.0f s") | middle_reset(&fade, (s.fade_ms >= 0 ? s.fade_ms : 5000) / 1000.0f)) o.fade_ms = (int)(fade * 1000);
    } else {
        ImGui::TextDisabled("song length: %s + %s fade", fmt_time(s.length_ms).c_str(), fmt_time(s.fade_ms).c_str());
    }
    ImGui::TextDisabled("Speed, key, amplification, echo and muted channels follow the current settings.");

    // ---- video
    ImGui::SeparatorText("Oscilloscope video (MP4)");
    struct Res { const char* name; int w, h; };
    static const Res res[] = {{"1280 x 720", 1280, 720},   {"1920 x 1080", 1920, 1080}, {"2560 x 1440", 2560, 1440},
                              {"3840 x 2160 (4K)", 3840, 2160}, {"1080 x 1080 (square)", 1080, 1080},
                              {"1080 x 1920 (vertical)", 1080, 1920}};
    int ri = 1;
    for (int i = 0; i < IM_ARRAYSIZE(res); ++i)
        if (res[i].w == o.width && res[i].h == o.height) ri = i;
    ImGui::SetNextItemWidth(190);
    if (ImGui::BeginCombo("Resolution", res[ri].name)) {
        for (int i = 0; i < IM_ARRAYSIZE(res); ++i)
            if (ImGui::Selectable(res[i].name, i == ri)) { o.width = res[i].w; o.height = res[i].h; }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    int fps_i = o.fps >= 60 ? 1 : 0;
    const char* fps_names[] = {"30 fps", "60 fps"};
    ImGui::SetNextItemWidth(90);
    if (ImGui::Combo("##fps", &fps_i, fps_names, 2)) o.fps = fps_i ? 60 : 30;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::SliderFloat("Line", &o.line_width, 1, 8, "%.1f px");
    middle_reset(&o.line_width, ExportOptions{}.line_width);
    ImGui::Checkbox("Glow", &o.glow);
    ImGui::SameLine();
    ImGui::Checkbox("Labels", &o.labels);
    ImGui::SameLine();
    ImGui::Checkbox("Title", &o.title);
    ImGui::TextDisabled("Layout, window, gain, normalize, trigger and stereo come from the Oscilloscope panel.");
    bool vid_ok = platform::video_supported();
    ImGui::BeginDisabled(!vid_ok);
    if (ImGui::Button("Export video", ImVec2(160, 0))) start_export(s, ExportKind::Video);
    ImGui::EndDisabled();
    if (!vid_ok)
        ImGui::TextColored(ImVec4(1, 0.7f, 0.4f, 1), web ? "This browser can't encode video (needs WebCodecs: Chrome, Edge, Safari 17+, Firefox 130+)."
                                                         : "Video export needs ffmpeg (sudo apt install ffmpeg).");

    // ---- audio
    ImGui::SeparatorText("Audio");
    const char* targets[] = {"Master mix", "All channels (master + 8 stems)", "One channel"};
    int ti = (int)o.target;
    ImGui::SetNextItemWidth(260);
    if (ImGui::Combo("##target", &ti, targets, 3)) o.target = (AudioTarget)ti;
    if (o.target == AudioTarget::Channel) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        int ch = o.channel + 1;
        if (ImGui::SliderInt("##ch", &ch, 1, 8, "Ch %d")) o.channel = ch - 1;
    }
    const char* fmts[] = {"WAV (lossless)", "FLAC (lossless)", "MP3", "Opus"};
    int fi = (int)o.format;
    if (!platform::format_supported(o.format)) fi = 0, o.format = AudioFormat::Wav;
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo("Format", fmts[fi])) {
        for (int i = 0; i < 4; ++i) {
            bool ok = platform::format_supported((AudioFormat)i);
            if (!ok) continue;
            if (ImGui::Selectable(fmts[i], i == fi)) o.format = (AudioFormat)i;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    const int rates[] = {32000, 44100, 48000};
    const char* rate_names[] = {"32 kHz (native)", "44.1 kHz", "48 kHz"};
    int rix = o.sample_rate == 32000 ? 0 : o.sample_rate == 44100 ? 1 : 2;
    ImGui::SetNextItemWidth(140);
    if (ImGui::Combo("##rate", &rix, rate_names, 3)) o.sample_rate = rates[rix];
    if (o.format == AudioFormat::Mp3) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110);
        ImGui::SliderInt("##kbps", &o.mp3_kbps, 128, 320, "%d kbps");
        middle_reset(&o.mp3_kbps, ExportOptions{}.mp3_kbps);
    }
    if (o.target != AudioTarget::Master) ImGui::Checkbox("Stereo stems (keep each channel's panning)", &o.stems_stereo);
    if (ImGui::Button("Export audio", ImVec2(160, 0))) start_export(s, ExportKind::Audio);
    ImGui::TextDisabled(web ? "Several files are downloaded as one .zip."
                            : "All channels: pick a folder; files are named \"<song> - ch1.wav\" etc.");
    ImGui::TextDisabled("Stems ignore mutes and echo; the master mix includes echo and respects mutes.");
    ImGui::EndChild();
}

enum Page { kLibrary, kPlaylist, kExport, kSettings, kKeys, kPageCount };

void draw_keys() {
    static const char* const keys[][2] = {
        {"Space / Ctrl+P", "Play / pause"},
        {"Ctrl+T / Ctrl+V", "Stop"},
        {"Ctrl+R", "Restart track"},
        {"Ctrl+Z / Ctrl+B", "Previous / next"},
        {"Shift+Up / Down", "Previous / next"},
        {"Shift+Left / Right", "Seek -5 s / +5 s"},
        {"Ctrl+Left / Right", "Speed -5% / +5%"},
        {"[ / ]", "Key -1 / +1 semitone"},
        {"Middle-click", "Reset a slider to its default"},
        {"Alt+Up / Down", "Volume"},
        {"Up / Down, Enter", "Select / play in playlist"},
        {"Ctrl+Up / Down", "Move playlist item"},
        {"Ctrl/Shift+Enter", "Random track"},
        {"Ctrl+O, Insert", "Open / add files"},
        {"Ctrl+S", "Save playlist"},
        {"Delete, Ctrl+Del", "Remove / clear playlist"},
        {"F1..F8", "Mute channel"},
        {"Ctrl+F1..F8", "Solo channel"},
        {"F9 / Ctrl+F9", "Invert mutes / unmute all"},
        {"F12", "Decimal / hex numbers"},
        {"V", "Big oscilloscope view"},
        {"Keypad 0/5/2/8/4/6", "Stop/play/next/prev/seek"},
        {"Keypad - / +", "Volume"},
    };
    ImGui::BeginChild("keys");
    if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, 190);
        ImGui::TableSetupColumn("action", ImGuiTableColumnFlags_WidthStretch);
        for (auto& k : keys) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(ImVec4(0.72f, 0.68f, 1.0f, 1), "%s", k[0]);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(k[1]);
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

// Sidebar entry: accent bar + tinted background when selected, optional badge.
bool nav_item(const char* label, bool selected, const char* badge = nullptr) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = 32;
    bool pressed = ImGui::InvisibleButton(label, ImVec2(w, h));
    bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kAccentSoft, 7);
        dl->AddRectFilled(ImVec2(p.x, p.y + 7), ImVec2(p.x + 3, p.y + h - 7), kAccent, 2);
    } else if (hov) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 12), 7);
    }
    float ty = p.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
    dl->AddText(ImVec2(p.x + 14, ty), selected ? kTextBright : hov ? IM_COL32(215, 215, 228, 255) : IM_COL32(170, 170, 185, 255), label);
    if (badge && *badge) {
        ImVec2 ts = g_font_small->CalcTextSizeA(g_font_small->FontSize, FLT_MAX, 0, badge);
        ImVec2 b1(p.x + w - 8, p.y + h * 0.5f + 9), b0(b1.x - ts.x - 12, p.y + h * 0.5f - 9);
        dl->AddRectFilled(b0, b1, selected ? kAccent : IM_COL32(255, 255, 255, 20), 9);
        dl->AddText(g_font_small, g_font_small->FontSize, ImVec2(b0.x + 6, b0.y + (18 - ts.y) * 0.5f),
                    selected ? IM_COL32(14, 14, 20, 255) : IM_COL32(190, 190, 205, 255), badge);
    }
    return pressed;
}

void draw_sidebar(int& page) {
    App& a = app();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.42f, 0.96f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.56f, 0.51f, 1.0f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.06f, 0.06f, 0.09f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 7));
    if (ImGui::Button("+  Open files", ImVec2(-1, 0))) platform::open_files_dialog(true);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    ImGui::SetItemTooltip("Open .spc files or playlists (Ctrl+O)");
    ImGui::Dummy(ImVec2(0, 4));

    char buf[32];
    small_caps("BROWSE");
    if (platform::is_web()) {
        int n = 0;
        for (auto& g : a.library) n += (int)g.tracks.size();
        snprintf(buf, sizeof buf, "%d", n);
        if (nav_item("Library", page == kLibrary, a.library_loaded ? buf : nullptr)) page = kLibrary;
    }
    snprintf(buf, sizeof buf, "%d", a.playlist.size());
    if (nav_item("Playlist", page == kPlaylist, buf)) page = kPlaylist;
    ImGui::Dummy(ImVec2(0, 4));
    small_caps("CREATE");
    ExportStatus es = platform::export_status();
    snprintf(buf, sizeof buf, "%.0f%%", es.progress * 100);
    if (nav_item("Export", page == kExport, es.running ? buf : nullptr)) page = kExport;

    // preferences pinned to the bottom, apart from the content pages
    float rest = ImGui::GetContentRegionAvail().y - (32 * 2 + ImGui::GetStyle().ItemSpacing.y * 2 + 10);
    if (rest > 0) ImGui::Dummy(ImVec2(0, rest));
    else ImGui::Dummy(ImVec2(0, 4)); // short window: the sidebar scrolls instead
    ImGui::Separator();
    if (nav_item("Settings", page == kSettings)) page = kSettings;
    if (nav_item("Shortcuts", page == kKeys)) page = kKeys;
}

void draw_page(const PlayerSnapshot& s, int page) {
    static const char* const titles[kPageCount][2] = {
        {"Library", "SPC sets bundled with the site. Click a song to play it."},
        {"Playlist", "Double-click to play, drag to reorder."},
        {"Export", "Render oscilloscope videos and per-channel audio."},
        {"Settings", "Sound, playback and display preferences."},
        {"Shortcuts", "Keyboard and mouse shortcuts."},
    };
    ImGui::PushFont(g_font_h2);
    ImGui::TextUnformatted(titles[page][0]);
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4);
    ImGui::TextDisabled("%s", titles[page][1]);
    ImGui::Dummy(ImVec2(0, 2));
    switch (page) {
    case kLibrary: draw_library(); break;
    case kPlaylist: draw_playlist(); break;
    case kExport: draw_export(s); break;
    case kSettings: draw_settings(); break;
    default: draw_keys(); break;
    }
}

// Oscilloscope / mixer card.
void draw_stage(const PlayerSnapshot& s, float height) {
    App& a = app();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
    ImGui::BeginChild("stage", ImVec2(0, height), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    const char* views[] = {"Oscilloscope", "Mixer"};
    if (segmented("view", &a.stage_view, views, 2)) mark_dirty();
    ImGui::SameLine();
    const char* big = a.scope_big ? "Exit big view" : "Big view";
    const ImGuiStyle& st = ImGui::GetStyle();
    float big_w = ImGui::CalcTextSize(big).x + st.FramePadding.x * 2;
    float right_w = big_w + (a.stage_view == 0 ? scope_controls_width() + st.ItemSpacing.x : 0);
    float avail = ImGui::GetContentRegionAvail().x;
    if (a.stage_view == 1) {
        SpcPlayer& p = *a.player;
        int mute = p.mute_mask();
        if (ImGui::Button("Unmute all")) { p.set_mute_mask(0); mark_dirty(); }
        ImGui::SetItemTooltip("Ctrl+F9");
        ImGui::SameLine();
        if (ImGui::Button("Invert")) { p.set_mute_mask(mute ^ 0xFF); mark_dirty(); }
        ImGui::SetItemTooltip("F9");
        ImGui::SameLine();
        avail = ImGui::GetContentRegionAvail().x;
    }
    if (avail > right_w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - right_w);
    else ImGui::NewLine();
    if (a.stage_view == 0) { draw_scope_controls(); ImGui::SameLine(); }
    if (ImGui::Button(big)) a.scope_big = !a.scope_big;
    ImGui::SetItemTooltip("Fill the window with the oscilloscope (V)");
    ImGui::Dummy(ImVec2(0, 1));
    if (a.stage_view == 0) draw_scope(s, 0);
    else draw_mixer(s, ImGui::GetContentRegionAvail());
    ImGui::EndChild();
}

void draw_status_bar(const PlayerSnapshot& s) {
    App& a = app();
    ImGui::PushFont(g_font_small);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1);
    if (!a.status.empty()) ImGui::TextColored(ImVec4(1, 0.72f, 0.42f, 1), "%s", a.status.c_str());
    else ImGui::TextDisabled("%s", !s.loaded ? "Ready" : s.ended ? "Finished" : s.playing ? "Playing" : "Paused");
    if (s.loaded) {
        char info[128];
        snprintf(info, sizeof info, "Main vol %d / %d     Echo %d / %d     Feedback %d     Delay %d ms     32 kHz S-DSP",
                 s.main_vol_l, s.main_vol_r, s.echo_vol_l, s.echo_vol_r, s.echo_feedback, s.echo_delay);
        float w = ImGui::CalcTextSize(info).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 20, ImGui::GetWindowContentRegionMax().x - w));
        ImGui::TextDisabled("%s", info);
    }
    ImGui::PopFont();
}

} // namespace

void draw_ui() {
    App& a = app();
    PlayerSnapshot s = a.player->snapshot();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("SNES SPC700 Player", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
    const float status_h = 18;
    draw_player_bar(s);
    if (a.scope_big) {
        draw_stage(s, ImGui::GetContentRegionAvail().y - status_h - ImGui::GetStyle().ItemSpacing.y);
        draw_status_bar(s);
        ImGui::End();
        return;
    }
    float avail_h = ImGui::GetContentRegionAvail().y;
    float stage_h = std::clamp(avail_h * 0.44f, std::min(170.0f, avail_h * 0.36f), 330.0f);
    draw_stage(s, stage_h);

    if (a.page < 0 || a.page >= kPageCount || (a.page == kLibrary && !platform::is_web()))
        a.page = platform::is_web() ? kLibrary : kPlaylist;
    int page = a.page;
    float bottom_h = ImGui::GetContentRegionAvail().y - status_h - ImGui::GetStyle().ItemSpacing.y;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 12));
    ImGui::BeginChild("nav", ImVec2(176, bottom_h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    draw_sidebar(page);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    if (page != a.page) { a.page = page; mark_dirty(); }
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 12));
    ImGui::BeginChild("page", ImVec2(0, bottom_h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    draw_page(s, a.page);
    ImGui::EndChild();
    draw_status_bar(s);
    ImGui::End();
}

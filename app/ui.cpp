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
      << "\nscope_trig=" << a.scope.trigger << "\nscope_stereo=" << a.scope.stereo_master << "\n";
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

void meter(const char* id, float value, ImVec2 size, ImU32 col) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, size);
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), IM_COL32(30, 30, 40, 255), 2);
    float w = std::clamp(value, 0.0f, 1.0f) * size.x;
    if (w > 0) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + size.y), col, 2);
}

void draw_header(const PlayerSnapshot& s) {
    App& a = app();
    ImGui::BeginChild("info", ImVec2(0, 112), ImGuiChildFlags_Borders);
    if (!s.loaded) {
        ImGui::TextDisabled("No file loaded");
        ImGui::TextWrapped(platform::is_web()
                               ? "Pick a song in the Library tab, or open / drop an .spc file from your computer."
                               : "Open an .spc file (Ctrl+O) or drag & drop files / playlists onto the window.");
    } else {
        const SpcTags& t = s.tags;
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.80f, 0.76f, 1.0f, 1));
        ImGui::SetWindowFontScale(1.25f);
        ImGui::TextUnformatted(t.title.empty() ? basename_of(s.filename).c_str() : t.title.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::PopStyleColor();
        auto row = [](const char* label, const std::string& v) {
            ImGui::TextDisabled("%s", label);
            ImGui::SameLine(80);
            ImGui::TextUnformatted(v.empty() ? "-" : v.c_str());
        };
        if (ImGui::BeginTable("tags", 2)) {
            ImGui::TableNextColumn(); row("Game", t.game);
            ImGui::TableNextColumn(); row("Artist", t.artist);
            ImGui::TableNextColumn(); row("Dumper", t.dumper);
            ImGui::TableNextColumn(); row("Date", t.date);
            ImGui::TableNextColumn(); row("Comment", t.comment);
            ImGui::TableNextColumn(); row("File", basename_of(s.filename));
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
    if (!a.status.empty()) {
        ImGui::TextColored(ImVec4(1, 0.7f, 0.4f, 1), "%s", a.status.c_str());
    }
}

void draw_transport(const PlayerSnapshot& s) {
    App& a = app();
    SpcPlayer& p = *a.player;
    ImVec2 bs(64, 0);
    if (ImGui::Button("Open", bs)) platform::open_files_dialog(true);
    ImGui::SameLine();
    if (ImGui::Button("|<<", ImVec2(44, 0))) a.next(-1);
    ImGui::SetItemTooltip("Previous (Shift+Up)");
    ImGui::SameLine();
    if (ImGui::Button(s.playing && !s.ended ? "Pause" : "Play", bs)) (s.playing && !s.ended) ? p.pause() : p.play();
    ImGui::SetItemTooltip("Play / pause (Space, Ctrl+P)");
    ImGui::SameLine();
    if (ImGui::Button("Stop", bs)) p.stop();
    ImGui::SameLine();
    if (ImGui::Button(">>|", ImVec2(44, 0))) a.next(+1);
    ImGui::SetItemTooltip("Next (Shift+Down)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130);
    int order = (int)a.order;
    if (ImGui::Combo("##order", &order, kOrderNames, IM_ARRAYSIZE(kOrderNames))) {
        a.order = (PlayOrder)order;
        mark_dirty();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Vol");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    float vol = (float)a.settings.volume * 100;
    if (ImGui::SliderFloat("##vol", &vol, 0, 100, "%.0f%%")) {
        a.settings.volume = vol / 100;
        a.apply_settings();
    }

    // seek bar
    double total = s.length_ms > 0 ? s.length_ms + s.fade_ms : std::max(s.position_ms + 1, 600000.0);
    float pos = g_seeking ? g_seek_value : (float)(s.position_ms / 1000.0);
    std::string label = fmt_time(pos * 1000) + " / " + (s.length_ms > 0 ? fmt_time(total) : "--:--");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##seek", &pos, 0, (float)(total / 1000.0), label.c_str())) {
        g_seek_value = pos;
    }
    if (ImGui::IsItemActivated()) {
        g_seeking = true;
        g_seek_value = pos;
    }
    if (ImGui::IsItemDeactivated()) {
        g_seeking = false;
        if (s.loaded) p.seek(g_seek_value * 1000.0);
    }
    // output level
    for (int c = 0; c < 2; ++c) g_peak[c] = std::max(g_peak[c] * 0.90f, c ? s.peak_r : s.peak_l);
    float w = ImGui::GetContentRegionAvail().x;
    meter("##pl", g_peak[0], ImVec2(w, 4), IM_COL32(120, 200, 140, 255));
    meter("##pr", g_peak[1], ImVec2(w, 4), IM_COL32(120, 200, 140, 255));
}

void draw_channels(const PlayerSnapshot& s) {
    App& a = app();
    SpcPlayer& p = *a.player;
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit;
    if (!ImGui::BeginTable("voices", 7, tf)) return;
    ImGui::TableSetupColumn("Ch", ImGuiTableColumnFlags_WidthFixed, 44);
    ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Vol L/R", ImGuiTableColumnFlags_WidthFixed, 72);
    ImGui::TableSetupColumn("Src", ImGuiTableColumnFlags_WidthFixed, 40);
    ImGui::TableSetupColumn("Pitch", ImGuiTableColumnFlags_WidthFixed, 58);
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("FX", ImGuiTableColumnFlags_WidthFixed, 34);
    ImGui::TableHeadersRow();
    int mute = p.mute_mask();
    for (int v = 0; v < 8; ++v) {
        const VoiceState& vs = s.voices[v];
        ImGui::TableNextRow();
        ImGui::PushID(v);
        ImGui::TableNextColumn();
        bool muted = mute >> v & 1;
        g_kon_flash[v] = vs.keyon && s.playing ? 1.0f : g_kon_flash[v] * 0.85f;
        ImVec4 col = muted ? ImVec4(0.35f, 0.12f, 0.12f, 1)
                           : ImVec4(0.18f + 0.4f * g_kon_flash[v], 0.17f + 0.3f * g_kon_flash[v], 0.30f + 0.5f * g_kon_flash[v], 1);
        ImGui::PushStyleColor(ImGuiCol_Button, col);
        char lbl[8];
        snprintf(lbl, sizeof lbl, "%d", v + 1);
        if (ImGui::Button(lbl, ImVec2(36, 0))) {
            if (ImGui::GetIO().KeyCtrl) p.set_mute_mask(0xFF & ~(1 << v));
            else p.set_mute_mask(mute ^ (1 << v));
            mark_dirty();
        }
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("Click: mute/unmute (F%d)\nCtrl+click: solo (Ctrl+F%d)", v + 1, v + 1);

        ImGui::TableNextColumn();
        float env = vs.envx / 127.0f;
        float tl = s.playing && !muted ? env * std::abs(vs.vol_l) / 127.0f : 0;
        float tr = s.playing && !muted ? env * std::abs(vs.vol_r) / 127.0f : 0;
        g_level[v][0] = std::max(g_level[v][0] * 0.88f, tl);
        g_level[v][1] = std::max(g_level[v][1] * 0.88f, tr);
        float w = ImGui::GetContentRegionAvail().x;
        ImU32 c = vs.noise ? IM_COL32(220, 170, 90, 255) : IM_COL32(130, 115, 240, 255);
        meter("##l", g_level[v][0], ImVec2(w, 8), c);
        meter("##r", g_level[v][1], ImVec2(w, 8), c);

        ImGui::TableNextColumn();
        if (a.hex) ImGui::Text("%02X %02X", vs.vol_l & 0xFF, vs.vol_r & 0xFF);
        else ImGui::Text("%d %d", vs.vol_l, vs.vol_r);
        ImGui::TableNextColumn();
        ImGui::Text(a.hex ? "%02X" : "%d", vs.srcn);
        ImGui::TableNextColumn();
        ImGui::Text(a.hex ? "%04X" : "%d", vs.pitch);
        ImGui::TableNextColumn();
        if (vs.pitch > 0) {
            // semitones relative to the sample's native rate (pitch 0x1000)
            double semis = 12.0 * std::log2(vs.pitch / 4096.0) + app().settings.transpose;
            ImGui::Text("%+.1f", semis);
        } else {
            ImGui::TextDisabled("-");
        }
        ImGui::TableNextColumn();
        ImGui::TextColored(vs.echo ? ImVec4(0.5f, 0.8f, 1, 1) : ImVec4(0.3f, 0.3f, 0.35f, 1), "E");
        ImGui::SameLine(0, 4);
        ImGui::TextColored(vs.noise ? ImVec4(1, 0.7f, 0.35f, 1) : ImVec4(0.3f, 0.3f, 0.35f, 1), "N");
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (ImGui::SmallButton("All on (Ctrl+F9)")) { p.set_mute_mask(0); mark_dirty(); }
    ImGui::SameLine();
    if (ImGui::SmallButton("Invert (F9)")) { p.set_mute_mask(mute ^ 0xFF); mark_dirty(); }
    ImGui::SameLine();
    ImGui::TextDisabled("  Main %d/%d  Echo %d/%d  FB %d  Delay %dms", s.main_vol_l, s.main_vol_r,
                        s.echo_vol_l, s.echo_vol_r, s.echo_feedback, s.echo_delay);
}

void draw_settings() {
    App& a = app();
    PlayerSettings& st = a.settings;
    bool changed = false;
    float speed = (float)st.speed * 100, amp = (float)st.amp * 100,
          sep = (float)st.separation * 100;
    auto slider = [&](const char* label, float* v, float lo, float hi, const char* fmt, float def) {
        ImGui::PushID(label);
        ImGui::TextUnformatted(label);
        ImGui::SameLine(130);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70);
        bool c = ImGui::SliderFloat("##s", v, lo, hi, fmt);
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
        ImGui::TextUnformatted("Key (transpose)");
        ImGui::SameLine(130);
        int semis = (int)std::lround(st.transpose);
        int cents = (int)std::lround((st.transpose - semis) * 100);
        const float w = ImGui::GetContentRegionAvail().x - 70;
        ImGui::SetNextItemWidth(w * 0.62f);
        bool c = ImGui::SliderInt("##semi", &semis, -12, 12, semis == 0 ? "0 semitones" : "%+d semitones");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shifts the key without changing speed ([ / ] keys). Right-click a slider to type a value.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70);
        c |= ImGui::SliderInt("##cents", &cents, -50, 50, cents == 0 ? "0 cents" : "%+d cents");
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
    bool endless = st.length_mode == LengthMode::Endless;
    if (ImGui::Checkbox("Endless", &endless)) {
        st.length_mode = endless ? LengthMode::Endless : LengthMode::Tag;
        changed = true;
    }
    ImGui::SameLine(130);
    changed |= ImGui::Checkbox("Skip after 3 s of silence", &st.silence_detect);
    float deflen = st.default_length_ms / 1000.0f, deffade = st.default_fade_ms / 1000.0f;
    ImGui::TextUnformatted("Default length");
    ImGui::SameLine(130);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("##deflen", &deflen, 10, 600, "%.0f s")) { st.default_length_ms = (int)(deflen * 1000); changed = true; }
    ImGui::SameLine();
    ImGui::TextUnformatted("fade");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    if (ImGui::SliderFloat("##deffade", &deffade, 0, 30, "%.0f s")) { st.default_fade_ms = (int)(deffade * 1000); changed = true; }
    ImGui::TextDisabled("(used when the SPC has no ID666 length)");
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

void draw_scope(const PlayerSnapshot& s, float height) {
    App& a = app();
    SpcPlayer& p = *a.player;
    ImGuiIO& io = ImGui::GetIO();

    // controls
    const char* layouts[] = {"Master", "Channels", "Channels + master"};
    int lay = (int)a.scope_layout;
    ImGui::SetNextItemWidth(150);
    if (ImGui::Combo("##layout", &lay, layouts, 3)) { a.scope_layout = (ScopeLayout)lay; mark_dirty(); }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    if (ImGui::SliderFloat("##win", &a.scope.window_ms, 5, 200, "Window %.0f ms")) mark_dirty();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    if (ImGui::SliderFloat("##gain", &a.scope.gain, 0.25f, 8, "Gain %.2fx", ImGuiSliderFlags_Logarithmic)) mark_dirty();
    ImGui::SameLine();
    if (ImGui::Checkbox("Normalize", &a.scope.normalize)) mark_dirty();
    ImGui::SetItemTooltip("Auto-scale each channel to its recent peak");
    ImGui::SameLine();
    if (ImGui::Checkbox("Trigger", &a.scope.trigger)) mark_dirty();
    ImGui::SetItemTooltip("Stabilize periodic waves (zero-crossing + correlation, like corrscope)");
    ImGui::SameLine();
    if (ImGui::Checkbox("Stereo", &a.scope.stereo_master)) mark_dirty();
    ImGui::SetItemTooltip("Show master left (blue) and right (pink) separately");
    ImGui::SameLine();
    if (ImGui::Button(a.scope_big ? "Exit big view (V)" : "Big view (V)")) a.scope_big = !a.scope_big;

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
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), IM_COL32(10, 10, 16, 255));
    int cols = size.x < 520 ? 2 : 4;
    auto cells = scope_layout(a.scope_layout, p0.x, p0.y, size.x, size.y, cols);
    int mute = p.mute_mask();
    float thick = size.y > 400 ? 2.0f : 1.5f;
    for (const ScopeCell& c : cells) {
        ImVec2 cp(c.x + 2, c.y + 2), cs(c.w - 4, c.h - 4);
        dl->AddRect(cp, ImVec2(cp.x + cs.x, cp.y + cs.y), IM_COL32(40, 38, 60, 255), 3);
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
        if (ImGui::SliderFloat("##len", &len, 1, 900, "%.0f s")) o.length_ms = (int)(len * 1000);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        if (ImGui::SliderFloat("fade##f", &fade, 0, 30, "%.0f s")) o.fade_ms = (int)(fade * 1000);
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
    }
    if (o.target != AudioTarget::Master) ImGui::Checkbox("Stereo stems (keep each channel's panning)", &o.stems_stereo);
    if (ImGui::Button("Export audio", ImVec2(160, 0))) start_export(s, ExportKind::Audio);
    ImGui::TextDisabled(web ? "Several files are downloaded as one .zip."
                            : "All channels: pick a folder; files are named \"<song> - ch1.wav\" etc.");
    ImGui::TextDisabled("Stems ignore mutes and echo; the master mix includes echo and respects mutes.");
    ImGui::EndChild();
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
    if (a.scope_big) {
        draw_transport(s);
        draw_scope(s, 0);
        ImGui::End();
        return;
    }
    draw_header(s);
    draw_transport(s);
    if (ImGui::CollapsingHeader("Oscilloscope", ImGuiTreeNodeFlags_DefaultOpen)) draw_scope(s, 220);
    if (ImGui::CollapsingHeader("Channels")) draw_channels(s);
    if (ImGui::BeginTabBar("tabs")) {
        if (platform::is_web() && ImGui::BeginTabItem("Library")) {
            draw_library();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Playlist")) {
            draw_playlist();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Export")) {
            draw_export(s);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Settings")) {
            draw_settings();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Keys")) {
            ImGui::BeginChild("keys");
            ImGui::TextUnformatted(
                "Space / Ctrl+P      Play / pause\n"
                "Ctrl+T / Ctrl+V     Stop\n"
                "Ctrl+R              Restart track\n"
                "Ctrl+Z / Ctrl+B     Previous / next\n"
                "Shift+Up / Down     Previous / next\n"
                "Shift+Left / Right  Seek -5 s / +5 s\n"
                "Ctrl+Left / Right   Speed -5% / +5%\n"
                "[ / ]               Key -1 / +1 semitone\n"
                "Alt+Up / Down       Volume\n"
                "Up / Down, Enter    Select / play in playlist\n"
                "Ctrl+Up / Down      Move playlist item\n"
                "Ctrl/Shift+Enter    Random track\n"
                "Ctrl+O, Insert      Open / add files\n"
                "Ctrl+S              Save playlist\n"
                "Delete, Ctrl+Del    Remove / clear playlist\n"
                "F1..F8              Mute channel\n"
                "Ctrl+F1..F8         Solo channel\n"
                "F9 / Ctrl+F9        Invert mutes / unmute all\n"
                "F12                 Decimal / hex numbers\n"
                "V                   Big oscilloscope view\n"
                "Keypad 0/5/2/8/4/6  Stop/play/next/prev/seek\n"
                "Keypad - / +        Volume");
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

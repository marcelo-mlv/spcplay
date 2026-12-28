// Application state shared by the native and web builds.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "exporter.h"
#include "playlist.h"
#include "scope.h"
#include "spc_player.h"

enum class PlayOrder { Sequential, RepeatAll, RepeatOne, Shuffle, Single };

struct LibraryTrack {
    std::string file;  // URL relative to the site
    std::string title;
    int length_ms = 0;
};
struct LibraryGame {
    std::string name;
    std::vector<LibraryTrack> tracks;
};

struct App {
    std::unique_ptr<SpcPlayer> player;
    PlayerSettings settings;
    Playlist playlist;
    int current = -1;  // playlist index being played, -1 = loose file
    int selected = -1; // playlist selection
    PlayOrder order = PlayOrder::Sequential;
    std::string status; // last error / info line
    bool hex = false;   // show numbers in hex (F12)
    bool was_playing_when_ended = false;
    std::vector<LibraryGame> library; // web only
    bool library_loaded = false;
    double seek_step_ms = 5000;
    bool quit = false;

    // oscilloscope
    ScopeStyle scope;
    ScopeLayout scope_layout = ScopeLayout::ChannelsAndMaster;
    bool scope_big = false; // scope fills the window
    int page = -1;          // sidebar page (Page enum in ui.cpp); -1 = default
    int stage_view = 0;     // 0 = oscilloscope, 1 = mixer

    ExportOptions export_opt;

    // Loads bytes into the player and starts playback.
    bool play_bytes(std::vector<uint8_t> bytes, const std::string& name);
    // Plays playlist entry `idx` (fetching data if needed).
    void play_entry(int idx);
    void next(int dir);
    void random_entry();
    // Adds a loaded file: plays it now and/or appends it to the playlist.
    void add_file(const std::string& location, const std::string& display,
                  std::shared_ptr<std::vector<uint8_t>> data, bool play_now, bool append);
    void apply_settings();
    void update(); // per-frame: handles track end / auto-advance
};

App& app();

// Platform layer (platform_native.cpp / platform_web.cpp)
namespace platform {
void init();
// Opens a file picker; results are delivered through App::add_file.
void open_files_dialog(bool append);
// Reads a file or URL asynchronously; callback runs on the UI thread.
void read_bytes(const std::string& location,
                std::function<void(bool ok, std::vector<uint8_t> data)> cb);
// Small key/value persistence (config file or localStorage).
void save_value(const std::string& key, const std::string& value);
std::string load_value(const std::string& key);
bool is_web();
// Playlist file import/export (native: file dialogs; web: download/upload).
void save_playlist_dialog();
void load_playlist_dialog();
void load_library(); // web: fetch songs.json
// Export (runs in the background; poll export_status()).
void start_export(ExportJob job);
ExportStatus export_status();
void cancel_export();
bool format_supported(AudioFormat f); // native: needs ffmpeg for non-WAV
bool video_supported();
} // namespace platform

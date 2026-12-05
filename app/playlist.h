#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct PlaylistEntry {
    std::string location; // file path (native) or URL (web library); empty for uploads
    std::string title;    // display text
    int length_ms = 0;
    std::shared_ptr<std::vector<uint8_t>> data; // cached bytes (always set for uploads)
};

struct Playlist {
    std::vector<PlaylistEntry> items;

    void add(PlaylistEntry e, int at = -1);
    void remove(int idx);
    void move(int idx, int dir); // dir -1 up / +1 down
    void clear() { items.clear(); }
    int size() const { return (int)items.size(); }

    // M3U text with "#EXTINF:<sec>,<title>" lines. Entries without a
    // location (uploads) are skipped.
    std::string to_m3u() const;
    // base_dir is prepended to relative paths.
    static Playlist from_m3u(const std::string& text, const std::string& base_dir);
    // SPC700 Player (Windows) .stk/.lst binary playlist.
    static Playlist from_stk(const std::vector<uint8_t>& data, const std::string& base_dir);
};

// Builds a display title from SPC tags, falling back to the file name.
std::string make_title(const std::vector<uint8_t>& spc, const std::string& filename);
std::string basename_of(const std::string& path);

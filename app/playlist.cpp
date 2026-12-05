#include "playlist.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "id666.h"

void Playlist::add(PlaylistEntry e, int at) {
    if (at < 0 || at > size())
        items.push_back(std::move(e));
    else
        items.insert(items.begin() + at, std::move(e));
}

void Playlist::remove(int idx) {
    if (idx >= 0 && idx < size()) items.erase(items.begin() + idx);
}

void Playlist::move(int idx, int dir) {
    int j = idx + dir;
    if (idx < 0 || idx >= size() || j < 0 || j >= size()) return;
    std::swap(items[idx], items[j]);
}

std::string Playlist::to_m3u() const {
    std::ostringstream o;
    o << "#EXTM3U\n";
    for (auto& e : items) {
        if (e.location.empty()) continue;
        o << "#EXTINF:" << e.length_ms / 1000 << "," << e.title << "\n" << e.location << "\n";
    }
    return o.str();
}

static bool is_absolute(const std::string& p) {
    return !p.empty() && (p[0] == '/' || p.find("://") != std::string::npos);
}

static std::string join(const std::string& base, std::string rel) {
    std::replace(rel.begin(), rel.end(), '\\', '/');
    if (rel.rfind("./", 0) == 0) rel = rel.substr(2);
    if (is_absolute(rel) || base.empty()) return rel;
    return base.back() == '/' ? base + rel : base + "/" + rel;
}

Playlist Playlist::from_m3u(const std::string& text, const std::string& base_dir) {
    Playlist pl;
    std::istringstream in(text);
    std::string line, pending_title;
    int pending_len = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("#EXTINF:", 0) == 0) {
            auto comma = line.find(',');
            pending_len = atoi(line.c_str() + 8) * 1000;
            pending_title = comma == std::string::npos ? "" : line.substr(comma + 1);
            continue;
        }
        if (line[0] == '#') continue;
        PlaylistEntry e;
        e.location = join(base_dir, line);
        e.title = pending_title.empty() ? basename_of(e.location) : pending_title;
        e.length_ms = pending_len;
        pl.add(std::move(e));
        pending_title.clear();
        pending_len = 0;
    }
    return pl;
}

Playlist Playlist::from_stk(const std::vector<uint8_t>& d, const std::string& base_dir) {
    // Layout observed in SPCPLAY.STK / *.LST:
    //   "SPCPLAY PLAYLIST" (16) | u32 count | u16 ? |
    //   count x { u16 0xFFFF | u16 path_len | u16 title_len | path | title }
    Playlist pl;
    if (d.size() < 22 || memcmp(d.data(), "SPCPLAY PLAYLIST", 16) != 0) return pl;
    auto u16 = [&](size_t p) { return (int)(d[p] | d[p + 1] << 8); };
    uint32_t count = d[16] | d[17] << 8 | d[18] << 16 | (uint32_t)d[19] << 24;
    size_t p = 22;
    for (uint32_t i = 0; i < count && p + 6 <= d.size(); ++i) {
        if (u16(p) != 0xFFFF) break;
        int plen = u16(p + 2), tlen = u16(p + 4);
        p += 6;
        if (p + plen + tlen > d.size()) break;
        PlaylistEntry e;
        e.location = join(base_dir, std::string((const char*)&d[p], plen));
        e.title = std::string((const char*)&d[p + plen], tlen);
        if (e.title.empty()) e.title = basename_of(e.location);
        p += plen + tlen;
        pl.add(std::move(e));
    }
    return pl;
}

std::string basename_of(const std::string& path) {
    auto s = path.find_last_of("/\\");
    std::string b = s == std::string::npos ? path : path.substr(s + 1);
    // decode %XX escapes from library URLs
    std::string out;
    for (size_t i = 0; i < b.size(); ++i) {
        if (b[i] == '%' && i + 2 < b.size() && isxdigit((unsigned char)b[i + 1]) && isxdigit((unsigned char)b[i + 2])) {
            out.push_back((char)strtol(b.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out.push_back(b[i]);
        }
    }
    return out;
}

std::string make_title(const std::vector<uint8_t>& spc, const std::string& filename) {
    SpcTags t = parse_spc_tags(spc.data(), spc.size());
    if (!t.title.empty()) return t.game.empty() ? t.title : t.title + " - " + t.game;
    return basename_of(filename);
}

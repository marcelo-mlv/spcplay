// Linux desktop platform layer: zenity/kdialog file pickers and a config dir.
#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>

#include "app.h"

namespace {

std::string config_dir() {
    const char* xdg = getenv("XDG_CONFIG_HOME");
    std::string base = xdg && *xdg ? xdg : std::string(getenv("HOME") ? getenv("HOME") : ".") + "/.config";
    std::string dir = base + "/spcplay";
    mkdir(base.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    return dir;
}

bool has_cmd(const char* name) {
    std::string cmd = std::string("command -v ") + name + " >/dev/null 2>&1";
    return system(cmd.c_str()) == 0;
}

std::vector<std::string> run_lines(const std::string& cmd) {
    std::vector<std::string> out;
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return out;
    std::string cur;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '\n') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back((char)c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    pclose(f);
    return out;
}

std::string shell_quote(const std::string& s) {
    std::string r = "'";
    for (char c : s) {
        if (c == '\'') r += "'\\''";
        else r += c;
    }
    return r + "'";
}

std::string g_last_dir;

std::vector<std::string> pick_files(bool save, const std::string& title) {
    std::string start = g_last_dir.empty() ? std::string(getenv("HOME") ? getenv("HOME") : ".") + "/" : g_last_dir;
    std::string cmd;
    if (has_cmd("zenity")) {
        cmd = "zenity --file-selection --title=" + shell_quote(title) + " --filename=" + shell_quote(start);
        if (save)
            cmd += " --save --confirm-overwrite --file-filter='Playlist | *.m3u'";
        else
            cmd += " --multiple --separator='\n'"
                   " --file-filter='SPC / playlists | *.spc *.SPC *.sp? *.m3u *.stk *.lst'"
                   " --file-filter='All files | *'";
    } else if (has_cmd("kdialog")) {
        cmd = save ? "kdialog --getsavefilename " + shell_quote(start) + " '*.m3u'"
                   : "kdialog --multiple --separate-output --getopenfilename " + shell_quote(start) +
                         " '*.spc *.SPC *.m3u *.stk *.lst'";
    } else {
        app().status = "Install zenity or kdialog for file dialogs, or drag & drop files onto the window.";
        return {};
    }
    cmd += " 2>/dev/null";
    auto files = run_lines(cmd);
    if (!files.empty()) {
        auto& f = files[0];
        g_last_dir = f.substr(0, f.find_last_of('/') + 1);
        platform::save_value("lastdir", g_last_dir);
    }
    return files;
}

} // namespace

namespace platform {

void init() { g_last_dir = load_value("lastdir"); }

bool is_web() { return false; }

void read_bytes(const std::string& location, std::function<void(bool, std::vector<uint8_t>)> cb) {
    std::ifstream in(location, std::ios::binary);
    if (!in) {
        cb(false, {});
        return;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
    cb(true, std::move(data));
}

void open_files_dialog(bool append) {
    auto files = pick_files(false, "Open SPC files");
    bool first = true;
    for (auto& path : files) {
        read_bytes(path, [&](bool ok, std::vector<uint8_t> d) {
            if (!ok) {
                app().status = "Cannot read " + path;
                return;
            }
            app().add_file(path, "", std::make_shared<std::vector<uint8_t>>(std::move(d)), first, append);
            first = false;
        });
    }
}

void save_playlist_dialog() {
    auto files = pick_files(true, "Save playlist");
    if (files.empty()) return;
    std::string path = files[0];
    if (path.size() < 4 || path.substr(path.size() - 4) != ".m3u") path += ".m3u";
    std::ofstream out(path);
    out << app().playlist.to_m3u();
    app().status = out ? "Saved " + path : "Cannot write " + path;
}

void load_playlist_dialog() { open_files_dialog(true); }

void load_library() {}

void save_value(const std::string& key, const std::string& value) {
    std::ofstream out(config_dir() + "/" + key + ".txt");
    out << value;
}

std::string load_value(const std::string& key) {
    std::ifstream in(config_dir() + "/" + key + ".txt");
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace platform

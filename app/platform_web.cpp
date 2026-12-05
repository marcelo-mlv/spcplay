// WebAssembly platform layer: browser file picker, fetch, localStorage.
#include <emscripten.h>
#include <emscripten/fetch.h>

#include <cstdlib>
#include <cstring>
#include <sstream>

#include "app.h"

namespace {

using ReadCb = std::function<void(bool, std::vector<uint8_t>)>;

void fetch_done(emscripten_fetch_t* f) {
    auto* cb = (ReadCb*)f->userData;
    bool ok = f->status == 200 || (f->status == 0 && f->numBytes > 0);
    std::vector<uint8_t> data;
    if (ok) data.assign((const uint8_t*)f->data, (const uint8_t*)f->data + f->numBytes);
    emscripten_fetch_close(f);
    (*cb)(ok, std::move(data));
    delete cb;
}

} // namespace

EM_JS(void, js_open_picker, (int append), {
    if (window.spcOpenPicker) window.spcOpenPicker(append);
});

EM_JS(void, js_download, (const char* name, const char* text), {
    const blob = new Blob([UTF8ToString(text)], {type : "audio/x-mpegurl"});
    const a = document.createElement("a");
    a.href = URL.createObjectURL(blob);
    a.download = UTF8ToString(name);
    document.body.appendChild(a);
    a.click();
    setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
});

EM_JS(void, js_store, (const char* key, const char* value), {
    try { localStorage.setItem("spcplay." + UTF8ToString(key), UTF8ToString(value)); } catch (e) {}
});

EM_JS(char*, js_load, (const char* key), {
    let v = null;
    try { v = localStorage.getItem("spcplay." + UTF8ToString(key)); } catch (e) {}
    return stringToNewUTF8(v || "");
});

extern "C" {

// Called from the page (file picker / drag & drop). flags bit0 = play now.
EMSCRIPTEN_KEEPALIVE void web_open_file(const char* name, uint8_t* bytes, int len, int flags) {
    auto data = std::make_shared<std::vector<uint8_t>>(bytes, bytes + len);
    free(bytes);
    std::string n = name;
    std::string lower = n;
    for (auto& c : lower) c = (char)tolower(c);
    bool playlist = lower.size() > 4 && (lower.substr(lower.size() - 4) == ".m3u" ||
                                         lower.substr(lower.size() - 4) == ".stk" ||
                                         lower.substr(lower.size() - 4) == ".lst");
    if (playlist)
        app().add_file(n, "", data, flags & 1, true);
    else // uploads have no URL: kept in memory only
        app().add_file("", make_title(*data, n), data, flags & 1, true);
}

} // extern "C"

namespace platform {

void init() { load_library(); }

bool is_web() { return true; }

void read_bytes(const std::string& location, ReadCb cb) {
    emscripten_fetch_attr_t attr;
    emscripten_fetch_attr_init(&attr);
    strcpy(attr.requestMethod, "GET");
    attr.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY;
    attr.onsuccess = fetch_done;
    attr.onerror = fetch_done;
    attr.userData = new ReadCb(std::move(cb));
    emscripten_fetch(&attr, location.c_str());
}

void open_files_dialog(bool append) { js_open_picker(append ? 1 : 0); }

void save_playlist_dialog() {
    js_download("spcplay.m3u", app().playlist.to_m3u().c_str());
    app().status = "Uploaded files are not included in saved playlists (only library songs).";
}

void load_playlist_dialog() { js_open_picker(1); }

// library.txt: "G<TAB>game" lines followed by "T<TAB>url<TAB>title<TAB>length_ms".
void load_library() {
    read_bytes("library.txt", [](bool ok, std::vector<uint8_t> d) {
        App& a = app();
        a.library_loaded = true;
        if (!ok) {
            a.status = "Could not load the song library.";
            return;
        }
        std::istringstream in(std::string(d.begin(), d.end()));
        std::string line;
        while (std::getline(in, line)) {
            std::vector<std::string> f;
            std::stringstream ls(line);
            std::string part;
            while (std::getline(ls, part, '\t')) f.push_back(part);
            if (f.size() >= 2 && f[0] == "G") {
                a.library.push_back({f[1], {}});
            } else if (f.size() >= 4 && f[0] == "T" && !a.library.empty()) {
                a.library.back().tracks.push_back({f[1], f[2], atoi(f[3].c_str())});
            }
        }
    });
}

void save_value(const std::string& key, const std::string& value) { js_store(key.c_str(), value.c_str()); }

std::string load_value(const std::string& key) {
    char* s = js_load(key.c_str());
    std::string r = s;
    free(s);
    return r;
}

} // namespace platform

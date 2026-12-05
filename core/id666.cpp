#include "id666.h"

#include <cstdio>
#include <cstring>

namespace {

std::string field(const uint8_t* data, size_t size, size_t off, size_t len) {
    if (off >= size) return {};
    if (off + len > size) len = size - off;
    std::string s;
    for (size_t i = 0; i < len; ++i) {
        char c = (char)data[off + i];
        if (c == 0) break;
        s.push_back(c);
    }
    // trim trailing spaces
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    // replace control chars; keep bytes >= 0x80 (often Shift-JIS / UTF-8)
    for (auto& c : s)
        if ((unsigned char)c < 0x20) c = ' ';
    return s;
}

bool is_digits_or_empty(const uint8_t* p, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = p[i];
        if (c == 0) {
            // remaining must be zero
            for (size_t j = i; j < len; ++j)
                if (p[j] != 0 && p[j] != ' ') return false;
            return true;
        }
        if (!(c >= '0' && c <= '9') && c != ' ') return false;
    }
    return true;
}

int parse_int_text(const uint8_t* p, size_t len) {
    int v = 0;
    bool any = false;
    for (size_t i = 0; i < len; ++i) {
        if (p[i] >= '0' && p[i] <= '9') {
            v = v * 10 + (p[i] - '0');
            any = true;
        } else if (p[i] == 0) {
            break;
        }
    }
    return any ? v : 0;
}

uint32_t le(const uint8_t* p, int n) {
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

// Some SPCs mark text vs binary unreliably; use the same heuristics as most
// players: the seconds/fade fields are digits in the text format.
bool looks_binary(const uint8_t* d) {
    const uint8_t* secs = d + 0xA9;
    const uint8_t* fade = d + 0xAC;
    bool text_ok = is_digits_or_empty(secs, 3) && is_digits_or_empty(fade, 5);
    // A text-format date field contains '/' or digits; binary artist starts at 0xB0
    // and the byte at 0xB0 is part of the fade in text format.
    if (!text_ok) return true;
    // Both all-zero: ambiguous, treat as text (fields empty either way).
    // If 0xB0 is a printable non-digit while text artist (0xB1) is empty-ish,
    // it's likely binary.
    uint8_t b0 = d[0xB0];
    if (b0 >= 'A' && d[0xB1] != 0 && d[0xA9] == 0 && d[0xAA] == 0) return true;
    return false;
}

} // namespace

SpcTags parse_spc_tags(const uint8_t* d, size_t size) {
    SpcTags t;
    if (size < 0x100) return t;
    if (d[0x23] != 26) {
        // no ID666 header; still try xid6 below
    } else {
        t.has_tags = true;
        t.title = field(d, size, 0x2E, 32);
        t.game = field(d, size, 0x4E, 32);
        t.dumper = field(d, size, 0x6E, 16);
        t.comment = field(d, size, 0x7E, 32);
        if (!looks_binary(d)) {
            t.date = field(d, size, 0x9E, 11);
            t.length_ms = parse_int_text(d + 0xA9, 3) * 1000;
            t.fade_ms = parse_int_text(d + 0xAC, 5);
            t.artist = field(d, size, 0xB1, 32);
        } else {
            uint32_t date = le(d + 0x9E, 4);
            if (date) {
                char buf[16];
                snprintf(buf, sizeof buf, "%02u/%02u/%04u", (date >> 8) & 0xFF, date & 0xFF,
                         (date >> 16) & 0xFFFF);
                t.date = buf;
            }
            t.length_ms = (int)le(d + 0xA9, 3) * 1000;
            t.fade_ms = (int)le(d + 0xAC, 4);
            t.artist = field(d, size, 0xB0, 32);
        }
        if (t.length_ms > 60 * 60 * 1000) t.length_ms = 0;
        if (t.fade_ms > 60 * 1000) t.fade_ms = 0;
    }

    // Extended ID666 (xid6) chunk after the 64 KB RAM + DSP + IPL area.
    const size_t xoff = 0x10200;
    if (size >= xoff + 8 && memcmp(d + xoff, "xid6", 4) == 0) {
        size_t end = xoff + 8 + le(d + xoff + 4, 4);
        if (end > size) end = size;
        size_t p = xoff + 8;
        int intro_ticks = -1, fade_ticks = -1;
        while (p + 4 <= end) {
            uint8_t id = d[p];
            uint8_t type = d[p + 1];
            uint16_t len = (uint16_t)le(d + p + 2, 2);
            const uint8_t* data = d + p + 4;
            size_t chunk = 4;
            if (type == 0) {
                // value stored in len field
            } else {
                chunk += (len + 3u) & ~3u;
                if (p + 4 + len > end) break;
            }
            auto str = [&] { return field(d, size, p + 4, len); };
            switch (id) {
            case 0x01: t.title = str(); break;
            case 0x02: t.game = str(); break;
            case 0x03: t.artist = str(); break;
            case 0x04: t.dumper = str(); break;
            case 0x07: t.comment = str(); break;
            case 0x30: if (type == 4 && len >= 4) intro_ticks = (int)le(data, 4); break;
            case 0x33: if (type == 4 && len >= 4) fade_ticks = (int)le(data, 4); break;
            default: break;
            }
            p += chunk;
        }
        if (intro_ticks > 0) t.length_ms = (int)((int64_t)intro_ticks / 64);
        if (fade_ticks >= 0) t.fade_ms = (int)((int64_t)fade_ticks / 64);
        t.has_tags = true;
    }
    return t;
}

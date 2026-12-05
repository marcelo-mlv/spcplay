// ID666 / xid6 tag parser for SPC files.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct SpcTags {
    std::string title;
    std::string game;
    std::string artist;
    std::string dumper;
    std::string comment;
    std::string date;
    int length_ms = 0; // play time before fade (0 = unknown)
    int fade_ms = 0;   // fade-out length (0 = unknown)
    bool has_tags = false;
};

// Parses the ID666 header (text or binary flavor) and the optional extended
// xid6 chunk. Never throws; returns empty tags for malformed input.
SpcTags parse_spc_tags(const uint8_t* data, size_t size);

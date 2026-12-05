// Headless test: renders an SPC to a WAV file and prints basic stats.
// usage: spc_render_test <file.spc> <out.wav> [seconds]
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

#include "spc_player.h"

static void put32(FILE* f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE* f, uint16_t v) { fwrite(&v, 2, 1, f); }

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s file.spc out.wav [seconds]\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
    const int rate = 48000;
    SpcPlayer p(rate);
    std::string err;
    if (!p.load(data, argv[1], &err)) {
        fprintf(stderr, "load failed: %s\n", err.c_str());
        return 1;
    }
    auto snap = p.snapshot();
    printf("title='%s' game='%s' artist='%s' dumper='%s' length=%dms fade=%dms\n",
           snap.tags.title.c_str(), snap.tags.game.c_str(), snap.tags.artist.c_str(),
           snap.tags.dumper.c_str(), snap.tags.length_ms, snap.tags.fade_ms);
    double secs = argc > 3 ? atof(argv[3]) : 10;
    long total = (long)(secs * rate);
    std::vector<int16_t> buf(total * 2);
    for (long i = 0; i < total; i += 1024)
        p.render(buf.data() + i * 2, (int)std::min<long>(1024, total - i));
    double rms = 0;
    for (auto s : buf) rms += (double)s * s;
    rms = std::sqrt(rms / buf.size());
    snap = p.snapshot();
    printf("rendered %.1fs rms=%.1f pos=%.0fms ended=%d\n", secs, rms, snap.position_ms, snap.ended);
    for (int v = 0; v < 8; ++v)
        printf(" v%d srcn=%d pitch=%04X envx=%d\n", v, snap.voices[v].srcn, snap.voices[v].pitch,
               snap.voices[v].envx);
    FILE* f = fopen(argv[2], "wb");
    uint32_t bytes = (uint32_t)(buf.size() * 2);
    fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 2); put32(f, rate); put32(f, rate * 4); put16(f, 4); put16(f, 16);
    fwrite("data", 1, 4, f); put32(f, bytes); fwrite(buf.data(), 2, buf.size(), f);
    fclose(f);
    return rms > 10 ? 0 : 1;
}

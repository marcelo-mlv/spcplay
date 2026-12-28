// Copies glyphs of a Dear ImGui font (atlas must be built) into a GlyphFont.
#include <memory>

#include "exporter.h"
#include "imgui.h"

std::shared_ptr<GlyphFont> glyph_font_from_imgui(ImFont* font) {
    unsigned char* px = nullptr;
    int w = 0, h = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    if (!px || !font) return nullptr;
    auto f = std::make_shared<GlyphFont>();
    f->atlas_w = w;
    f->atlas_h = h;
    f->alpha.resize((size_t)w * h);
    for (size_t i = 0; i < f->alpha.size(); ++i) f->alpha[i] = px[i * 4 + 3];
    f->size = font->FontSize;
    for (int c = 32; c < 127; ++c) {
        const ImFontGlyph* g = font->FindGlyphNoFallback((ImWchar)c);
        if (!g) continue;
        f->glyphs[c] = {g->X0, g->Y0, g->X1, g->Y1, g->U0 * w, g->V0 * h, g->U1 * w, g->V1 * h, g->AdvanceX, true};
    }
    return f;
}

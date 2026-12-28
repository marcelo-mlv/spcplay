// SDL2 + Dear ImGui entry point shared by the Linux and WebAssembly builds.
#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdio>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

void draw_ui();
void load_config();
void save_config();
void handle_shortcuts();

namespace {
#include "font_roboto.inc"

SDL_Window* g_window = nullptr;

// Closing the window while an export is rendering: ask first (system message
// box). If the user quits anyway, cancel the export and give it a moment to
// stop ffmpeg and delete its temporary files.
static bool confirm_quit() {
    if (!platform::export_status().running) return true;
#ifdef __EMSCRIPTEN__
    return true; // the page's beforeunload handler asks instead
#else
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Keep exporting"},
        {0, 1, "Quit anyway"},
    };
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING, g_window, "Export in progress",
        "A video/audio export is still rendering.\n"
        "If you quit now it will be cancelled and the file will not be saved.\n\n"
        "Are you sure you want to quit?",
        SDL_arraysize(buttons), buttons, nullptr};
    int choice = 0;
    if (SDL_ShowMessageBox(&box, &choice) != 0) choice = 1; // no dialog available: just quit
    if (choice != 1) return false;
    platform::cancel_export();
    for (int i = 0; i < 100 && platform::export_status().running; ++i) SDL_Delay(50);
    return true;
#endif
}
SDL_Renderer* g_renderer = nullptr;
SDL_AudioDeviceID g_audio = 0;

std::atomic<uint64_t> g_cb_written{0};   // scope frames written at last callback
std::atomic<uint64_t> g_cb_ticks{0};     // performance counter at last callback
int g_buffer_frames = 1024;
int g_rate = 48000;

void audio_cb(void*, Uint8* stream, int len) {
    SpcPlayer& p = *app().player;
    p.render((int16_t*)stream, len / 4);
    // Only restart the clock when new scope samples arrived. While paused the
    // callback keeps running (writing silence); restarting the clock then would
    // make the oscilloscope jump back and forth inside the last buffer.
    uint64_t written = p.scope_written();
    if (written != g_cb_written || !g_cb_ticks) {
        g_cb_written = written;
        g_cb_ticks = SDL_GetPerformanceCounter();
    }
}

void frame() {
#ifdef __EMSCRIPTEN__
    // Keep the SDL window in sync with the CSS size of the canvas.
    double cw, ch;
    emscripten_get_element_css_size("#canvas", &cw, &ch);
    int w, h;
    SDL_GetWindowSize(g_window, &w, &h);
    if ((int)cw != w || (int)ch != h) SDL_SetWindowSize(g_window, (int)cw, (int)ch);
#endif
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        ImGui_ImplSDL2_ProcessEvent(&e);
        if (e.type == SDL_QUIT && confirm_quit()) app().quit = true;
        if (e.type == SDL_DROPFILE) {
            std::string path = e.drop.file;
            SDL_free(e.drop.file);
            platform::read_bytes(path, [path](bool ok, std::vector<uint8_t> d) {
                if (!ok) {
                    app().status = "Cannot read " + path;
                    return;
                }
                auto data = std::make_shared<std::vector<uint8_t>>(std::move(d));
                app().add_file(path, "", data, true, true);
            });
        }
    }
    app().update();

    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    handle_shortcuts();
    draw_ui();
    ImGui::Render();
    SDL_SetRenderDrawColor(g_renderer, 14, 14, 18, 255);
    SDL_RenderClear(g_renderer);
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), g_renderer);
    SDL_RenderPresent(g_renderer);
}

void apply_style() {
    // Dark "studio" theme: flat cards on a near-black background, one accent.
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowPadding = ImVec2(12, 12);
    s.FramePadding = ImVec2(10, 5);
    s.ItemSpacing = ImVec2(8, 7);
    s.ItemInnerSpacing = ImVec2(6, 4);
    s.WindowRounding = 0;
    s.ChildRounding = 10;
    s.FrameRounding = 6;
    s.PopupRounding = 8;
    s.GrabRounding = 6;
    s.TabRounding = 6;
    s.ScrollbarRounding = 8;
    s.ScrollbarSize = 10;
    s.GrabMinSize = 10;
    s.ChildBorderSize = 1;
    s.FrameBorderSize = 0;
    s.SeparatorTextBorderSize = 1;
    s.SeparatorTextPadding = ImVec2(0, 4);
    ImVec4* c = s.Colors;
    const ImVec4 accent(0.48f, 0.42f, 0.96f, 1.0f); // SNES purple
    c[ImGuiCol_Text] = ImVec4(0.90f, 0.90f, 0.94f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.50f, 0.50f, 0.58f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.055f, 0.07f, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0.085f, 0.085f, 0.11f, 1);
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.10f, 0.13f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.13f, 0.17f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.17f, 0.17f, 0.23f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.21f, 0.20f, 0.30f, 1);
    c[ImGuiCol_Button] = ImVec4(0.15f, 0.15f, 0.20f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.22f, 0.21f, 0.32f, 1);
    c[ImGuiCol_ButtonActive] = accent;
    c[ImGuiCol_Header] = ImVec4(0.48f, 0.42f, 0.96f, 0.22f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.48f, 0.42f, 0.96f, 0.32f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.48f, 0.42f, 0.96f, 0.45f);
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.62f, 0.57f, 1.0f, 1);
    c[ImGuiCol_CheckMark] = ImVec4(0.66f, 0.61f, 1.0f, 1);
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.07f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.10f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.18f);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.25f);
    c[ImGuiCol_Tab] = ImVec4(0.13f, 0.13f, 0.17f, 1);
    c[ImGuiCol_TabHovered] = ImVec4(0.22f, 0.21f, 0.32f, 1);
    c[ImGuiCol_TabSelected] = ImVec4(0.26f, 0.23f, 0.45f, 1);
    c[ImGuiCol_PlotHistogram] = accent;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
    c[ImGuiCol_TableBorderLight] = ImVec4(1, 1, 1, 0.05f);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.11f, 0.11f, 0.14f, 1);
}

} // namespace

ImFont* g_video_font = nullptr;
ImFont* g_font_title = nullptr; // song title
ImFont* g_font_h2 = nullptr;    // page titles, channel numbers
ImFont* g_font_small = nullptr; // captions, mixer details

// Estimated scope frame currently leaving the speakers: the last callback
// filled one device buffer ahead of playback; advance with wall-clock time.
uint64_t audio_play_cursor() {
    uint64_t written = g_cb_written, ticks = g_cb_ticks;
    if (!ticks) return written;
    double elapsed = (double)(SDL_GetPerformanceCounter() - ticks) / SDL_GetPerformanceFrequency();
    double pos = (double)written - g_buffer_frames + elapsed * g_rate;
    if (pos > (double)written) pos = (double)written;
    if (pos < 0) pos = 0;
    return (uint64_t)pos;
}

int audio_rate() { return g_rate; }

int main(int argc, char** argv) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

    SDL_AudioSpec want{}, have{};
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
#ifdef __EMSCRIPTEN__
    want.samples = 2048;
#else
    want.samples = 1024;
#endif
    want.callback = audio_cb;
    // Player must exist before the device starts calling back.
    app().player.reset(new SpcPlayer(want.freq));
    g_audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!g_audio) {
        fprintf(stderr, "SDL_OpenAudioDevice: %s\n", SDL_GetError());
    } else {
        if (have.freq != want.freq) {
            SDL_LockAudioDevice(g_audio);
            app().player.reset(new SpcPlayer(have.freq));
            SDL_UnlockAudioDevice(g_audio);
        }
        g_rate = have.freq;
        g_buffer_frames = have.samples;
    }

    int win_w = 880, win_h = 860;
    SDL_Rect usable;
    // Fit small screens; ignore implausible values some compositors report.
    if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w >= 640 && usable.h >= 600) {
        win_w = std::min(win_w, usable.w);
        win_h = std::min(win_h, usable.h - 40);
    }
    g_window = SDL_CreateWindow("SNES SPC700 Player", SDL_WINDOWPOS_CENTERED,
                                SDL_WINDOWPOS_CENTERED, win_w, win_h,
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!g_window) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, -1, 0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    apply_style();

    io.Fonts->AddFontFromMemoryCompressedTTF(roboto_medium_compressed_data,
                                             roboto_medium_compressed_size, 16.0f);
    g_font_title = io.Fonts->AddFontFromMemoryCompressedTTF(roboto_medium_compressed_data,
                                                            roboto_medium_compressed_size, 25.0f);
    g_font_h2 = io.Fonts->AddFontFromMemoryCompressedTTF(roboto_medium_compressed_data,
                                                         roboto_medium_compressed_size, 19.0f);
    g_font_small = io.Fonts->AddFontFromMemoryCompressedTTF(roboto_medium_compressed_data,
                                                            roboto_medium_compressed_size, 13.0f);
    // Larger copy used only for text drawn into exported videos.
    g_video_font = io.Fonts->AddFontFromMemoryCompressedTTF(roboto_medium_compressed_data,
                                                            roboto_medium_compressed_size, 48.0f);

    ImGui_ImplSDL2_InitForSDLRenderer(g_window, g_renderer);
    ImGui_ImplSDLRenderer2_Init(g_renderer);

    platform::init();
    load_config();
    app().apply_settings();

    // Files given on the command line are queued and the first one played.
    for (int i = 1; i < argc; ++i) {
        std::string path = argv[i];
        bool first = i == 1;
        platform::read_bytes(path, [path, first](bool ok, std::vector<uint8_t> d) {
            if (!ok) return;
            auto data = std::make_shared<std::vector<uint8_t>>(std::move(d));
            app().add_file(path, "", data, first, true);
        });
    }
    if (g_audio) SDL_PauseAudioDevice(g_audio, 0);

#ifdef __EMSCRIPTEN__
    emscripten_set_main_loop(frame, 0, true);
#else
    while (!app().quit) frame();
    save_config();
    SDL_CloseAudioDevice(g_audio);
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(g_renderer);
    SDL_DestroyWindow(g_window);
    SDL_Quit();
#endif
    return 0;
}

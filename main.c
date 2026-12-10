#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#ifndef __EMSCRIPTEN__
#include <SDL3_image/SDL_image.h>
#else
#include <emscripten.h>
#endif
#include "gui.h"
#include "paint.h"
#include <stdio.h>

static const char *font_candidates[] = {
#ifdef __EMSCRIPTEN__
    "/fonts/DejaVuSans.ttf",
#endif
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    NULL
};

static const char *bold_candidates[] = {
#ifdef __EMSCRIPTEN__
    "/fonts/DejaVuSans-Bold.ttf",
#endif
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
    "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
    "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    NULL
};

static const char *find_font(const char **list)
{
    for (int i = 0; list[i]; i++) {
        FILE *f = fopen(list[i], "rb");
        if (f) { fclose(f); return list[i]; }
    }
    return NULL;
}

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    Gui *gui;
    PaintApp *app;
    TTF_Font *font;
    TTF_Font *font_bold;
    TTF_Font *font_small;
#ifdef DEBUG
    bool selftest;
    int frame_limit;
    int frame;
#endif
} AppContext;

static AppContext g_app;

static bool app_init(int argc, char **argv)
{
#ifdef DEBUG
    g_app.selftest = false;
    g_app.frame_limit = 0;
    for (int i = 1; i < argc; i++) {
        if (SDL_strcmp(argv[i], "--selftest") == 0) {
            g_app.selftest = true;
            g_app.frame_limit = 60;
        }
    }
#endif
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }
    if (!TTF_Init()) {
        fprintf(stderr, "TTF_Init failed: %s\n", SDL_GetError());
        return false;
    }

    int window_w = 1280;
    int window_h = 720;
#ifndef __EMSCRIPTEN__
    float content_scale = 1.0f;
    float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (s > 0.0f) content_scale = s;
    window_w = (int)(1280.0f * content_scale + 0.5f);
    window_h = (int)(720.0f * content_scale + 0.5f);
#endif
#ifdef __EMSCRIPTEN__
    Uint64 window_flags = SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_FILL_DOCUMENT;
#else
    Uint64 window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#endif
    g_app.window = SDL_CreateWindow("sloPaint", window_w, window_h, window_flags);
    if (!g_app.window) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }

    g_app.renderer = SDL_CreateRenderer(g_app.window, NULL);
    if (!g_app.renderer) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetRenderVSync(g_app.renderer, 1);

    const char *regular_path = find_font(font_candidates);
    const char *bold_path = find_font(bold_candidates);
    g_app.font = regular_path ? TTF_OpenFont(regular_path, 15.0f) : NULL;
    g_app.font_bold = bold_path ? TTF_OpenFont(bold_path, 15.0f) : NULL;
    g_app.font_small = regular_path ? TTF_OpenFont(regular_path, 12.0f) : NULL;
    if (!g_app.font) {
        fprintf(stderr, "Could not load a UI font. Install DejaVu or Liberation fonts.\n");
    }

    g_app.gui = gui_create(g_app.window, g_app.renderer);
    gui_set_fonts(g_app.gui, g_app.font, g_app.font_bold, g_app.font_small);
    g_app.app = paint_create(g_app.window, g_app.renderer, g_app.gui, regular_path);

    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-') {
            paint_open(g_app.app, argv[i]);
            break;
        }
    }
    return true;
}

static void app_shutdown(void)
{
    if (g_app.app) {
        paint_destroy(g_app.app);
        g_app.app = NULL;
    }
    if (g_app.gui) {
        gui_destroy(g_app.gui);
        g_app.gui = NULL;
    }
    if (g_app.font) TTF_CloseFont(g_app.font);
    if (g_app.font_bold) TTF_CloseFont(g_app.font_bold);
    if (g_app.font_small) TTF_CloseFont(g_app.font_small);
    g_app.font = g_app.font_bold = g_app.font_small = NULL;
    if (g_app.renderer) {
        SDL_DestroyRenderer(g_app.renderer);
        g_app.renderer = NULL;
    }
    if (g_app.window) {
        SDL_DestroyWindow(g_app.window);
        g_app.window = NULL;
    }
    TTF_Quit();
    SDL_Quit();
}

static void app_frame(void *arg)
{
    (void)arg;
    if (!g_app.gui || !g_app.gui->running) {
#ifdef __EMSCRIPTEN__
        emscripten_cancel_main_loop();
#endif
        return;
    }

    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) {
            paint_request_quit(g_app.app);
            continue;
        }
        gui_handle_event(g_app.gui, &e);
        paint_on_event(g_app.app, &e);
    }
    paint_update(g_app.app);
    gui_render(g_app.gui);

    SDL_RenderPresent(g_app.renderer);

#ifdef DEBUG
    if (g_app.selftest) {
        g_app.frame++;
        if (g_app.frame >= g_app.frame_limit) g_app.gui->running = false;
    }
#endif
#ifndef __EMSCRIPTEN__
    SDL_Delay(1);
#endif
}

int main(int argc, char **argv)
{
    if (!app_init(argc, argv)) {
        app_shutdown();
        return 1;
    }

#ifdef __EMSCRIPTEN__
    emscripten_set_main_loop_arg(app_frame, NULL, 0, 1);
    return 0;
#else
    while (g_app.gui->running) app_frame(NULL);

#ifdef DEBUG
    if (g_app.selftest) printf("selftest: rendered %d frames OK\n", g_app.frame);
#endif

    app_shutdown();
    return 0;
#endif
}

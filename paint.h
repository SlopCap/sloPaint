#ifndef PAINT_H
#define PAINT_H

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include "gui.h"

typedef struct PaintApp PaintApp;

PaintApp *paint_create(SDL_Window *window, SDL_Renderer *renderer, Gui *gui, const char *font_path);
void paint_destroy(PaintApp *app);
void paint_on_event(PaintApp *app, const SDL_Event *e);
void paint_update(PaintApp *app);
void paint_open(PaintApp *app, const char *path);
void paint_save(PaintApp *app, const char *path);
void paint_request_quit(PaintApp *app);

#endif

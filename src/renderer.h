#ifndef TERMO_RENDERER_H
#define TERMO_RENDERER_H

#include "config.h"
#include "font.h"

#include <SDL3/SDL.h>
#include <ghostty/vt.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Renderer Renderer;

bool renderer_init(Renderer **out, SDL_Window *window, SDL_Renderer *sdl,
                   const TermoConfig *config, float pixel_scale, char *err,
                   size_t err_cap);
void renderer_free(Renderer *r);

/* Reload fonts at a new pixel scale (e.g. moving between displays). */
bool renderer_reload_font(Renderer *r, const TermoConfig *config,
                          float pixel_scale, char *err, size_t err_cap);

int renderer_cell_width(const Renderer *r);
int renderer_cell_height(const Renderer *r);

/* Force a complete redraw on the next draw (selection/theme changes). */
void renderer_invalidate(Renderer *r);

/* Draw dirty rows to the retained screen texture and present. Returns true if
 * a frame was presented. */
bool renderer_draw(Renderer *r, GhosttyRenderState state,
                   GhosttyRenderStateDirty dirty, uint16_t cols, uint16_t rows);

/* Read back the retained screen texture as a surface (for tests and future
 * screenshots). Caller destroys the surface with SDL_DestroySurface(). */
bool renderer_readback(Renderer *r, SDL_Surface **out);

#endif

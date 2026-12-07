/*
 * sdl3_internal.h — State shared between the SDL3 backend translation units.
 *
 * Owner: engine-core (src/platform/). Private to sdl3_*.c.
 * Thread-safety: main thread only.
 */
#ifndef SC_SDL3_INTERNAL_H
#define SC_SDL3_INTERNAL_H

#include <SDL3/SDL.h>

#include "platform_private.h"

extern SDL_Window *g_sdl_window;     /* NULL in runtime --headless mode */
extern bool        g_sdl_headless;
extern bool        g_sdl_focused;

void sc_sdl3_input_init(void);
void sc_sdl3_input_shutdown(void);

#endif /* SC_SDL3_INTERNAL_H */

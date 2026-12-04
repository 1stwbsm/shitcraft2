/*
 * sc_ui.h — Immediate-mode UI with SDF fonts (shipped UI; cimgui is debug-only).
 *
 * Owner: Lead (contract) / ui-ux (src/ui/).
 * Thread-safety: main thread only, between sc_ui_begin_frame and sc_ui_end_frame.
 * Visual language: gritty military-industrial; original layout — see docs/DESIGN.md §UI.
 */
#ifndef SC_UI_H
#define SC_UI_H

#include "sc_types.h"

#define SC_UI_API_VERSION 1

typedef uint32_t sc_ui_id;
typedef struct sc_rect { float x, y, w, h; } sc_rect;

bool sc_ui_init(void);
void sc_ui_shutdown(void);
void sc_ui_begin_frame(float dt, int32_t width, int32_t height);
void sc_ui_end_frame(void);            /* builds draw lists; renderer draws in SC_PASS_UI */
bool sc_ui_wants_input(void);          /* menus/console capturing input */

/* Primitives */
void  sc_ui_rect(sc_rect r, uint32_t rgba, float corner_radius);
void  sc_ui_text(float x, float y, float px, uint32_t rgba, const char *utf8);
float sc_ui_text_width(float px, const char *utf8);
void  sc_ui_image(sc_rect r, uint32_t texture, sc_vec4 uv, uint32_t tint);

/* Widgets (return true on activation/change) */
bool sc_ui_button(const char *label, sc_rect r);
bool sc_ui_slider_float(const char *label, sc_rect r, float *v, float lo, float hi);
bool sc_ui_checkbox(const char *label, sc_rect r, bool *v);
bool sc_ui_text_input(const char *label, sc_rect r, char *buf, uint32_t cap);

/* HUD notifications (kill feed, damage indicators) are driven by events; this is a direct hook. */
void sc_ui_notify(const char *utf8, float seconds);

#endif /* SC_UI_H */

# 0001 — Engine lifecycle, frame/tick hooks and headless mode in the public contracts

Author: engine-core · Status: proposed · Affects: `sc_core.h`, `sc_platform.h` (additive only)

## Motivation
M1 needed APIs that the v1 contracts don't declare. They live in engine-core private
headers for now (`src/core/core_private.h`, `src/platform/platform_private.h`,
`src/ecs/ecs_private.h`), which other modules must not include. Several of them will be needed
outside engine-core:

* **qa-tester / tools**: core init/shutdown with a leak count, quit request, scripted input, headless.
* **render-graphics**: per-thread frame arena reset point, GPU timer feed into the profiler,
  F3 overlay data (`sc_prof_frame_stats`), drawable size.
* **ui-ux**: console line editor, log ring, cvar iteration for the settings screen, text capture.

## Proposed header diff (additive; no existing signature changes)
```c
/* sc_core.h */
typedef struct sc_core_desc { const char *user_dir, *assets_dir, *log_file;
                              sc_log_level log_level; bool log_stdout, load_user_config; } sc_core_desc;
bool   sc_core_init(const sc_core_desc *desc);          /* main */
size_t sc_core_shutdown(bool save_user_config);         /* returns leaked block count */
void   sc_core_request_quit(void);  bool sc_core_quit_requested(void);
uint64_t sc_core_frame_index(void);

typedef struct sc_prof_stat { const char *name; double ms_total, ms_main; uint32_t calls; } sc_prof_stat;
uint32_t sc_prof_frame_stats(sc_prof_stat *out, uint32_t max);
void     sc_prof_gpu_report(const char *pass_name, double ms);   /* RHI timer queries */
bool     sc_prof_overlay_enabled(void);

uint32_t    sc_cvar_count(void);  sc_cvar *sc_cvar_at(uint32_t i);
const char *sc_cvar_name(const sc_cvar *);  const char *sc_cvar_help(const sc_cvar *);

/* sc_platform.h */
bool sc_platform_init_ex(const sc_window_desc *desc, bool headless);
void sc_input_set_text_capture(bool enabled);
typedef struct sc_input_text_sink { void (*on_text)(const char *, void *);
    void (*on_key)(int32_t scancode, bool ctrl, bool shift, void *); void *user; } sc_input_text_sink;
void sc_input_set_text_sink(const sc_input_text_sink *sink);
void sc_input_tick_begin(void);    /* main loop, before SC_PHASE_INPUT */
```
Implementations exist today with exactly these signatures in the private headers; adopting the
proposal means moving the declarations and bumping `SC_CORE_API_VERSION` / `SC_PLATFORM_API_VERSION` to 2.

## Migration
None for existing code. engine-core removes the duplicates from the private headers once merged.
